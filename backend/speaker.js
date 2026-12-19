// Loa thông báo văn phòng (firmware demo 08 "office-speaker").
//  - Thư viện câu thông báo: gõ chữ -> Hub đọc bằng giọng Google (tiếng Việt) -> nén IMA-ADPCM 24 kHz, lưu DB.
//  - Phát ngay, hẹn giờ theo ngày trong tuần, tự phát theo sự kiện khu tắm, giờ im lặng, âm lượng.
//  - Loa tải file âm thanh qua GET /api/speaker/clip/<sha> (xác thực bằng DEVICE_TOKEN như WebSocket),
//    lưu đệm trong flash nên câu lặp lại không phải tải lại.
const crypto = require('crypto');

const FW = 'office-speaker';
const RATE = 24000;                // Google TTS trả MP3 24 kHz mono: giữ nguyên, không cần đổi tần số
const MAX_TEXT = 500;
const PLAY_TTL_MS = 120e3;         // lệnh phát quá 2 phút chưa tới được loa thì bỏ (không phát muộn)
const DEFAULTS = { volume: 70, chime: true, quiet: { enabled: true, from: '21:00', to: '06:30' }, dedupe_s: 60 };
// Sự kiện khu tắm có thể đọc ra loa. Biến: {o} số ô, {cua} tên cửa, {tram} số lối vào, {node} tên node,
// {phong} tên phòng tắm, {khu} khu, {site} tên site, {lydo} lý do cửa chưa mở
const EVENTS = {
  stall_fail: { name: 'Ô tắm không đạt', template: 'Chú ý, ô tắm số {o} chưa đạt, đề nghị tắm lại.', enabled: true },
  group_hold: { name: 'Hết giờ nhưng nhóm chưa được qua khu sạch', template: 'Chú ý, {lydo}, chưa được qua khu sạch.', enabled: true },
  group_early: { name: 'Có người qua khu sạch khi chưa được phép', template: 'Chú ý, có người qua {cua} khu sạch khi nhóm chưa tắm đạt.', enabled: true },
  door_alarm: { name: 'Cửa khu sạch mở quá lâu', template: 'Chú ý, cửa {cua} đang mở quá lâu.', enabled: true },
  soap_low:   { name: 'Bình sát trùng lối vào sắp hết', template: 'Bình sát trùng ở lối vào số {tram} sắp hết dung dịch.', enabled: true },
  node_lost:  { name: 'Node mất kết nối', template: '{node} mất kết nối với bộ trung tâm.', enabled: false },
  sensor_fault: { name: 'Ô tắm lỗi cảm biến', template: 'Ô tắm số {o} bị lỗi {cambien}, đề nghị kiểm tra.', enabled: false },
};

// ---------------------------------------------------------------- âm thanh ----
const STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
  107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
  876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
  5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
  27086, 29794, 32767];
const IDX = [-1, -1, -1, -1, 2, 4, 6, 8];

// IMA-ADPCM giống firmware/tools/google_tts_gateway.py: "ADP1" + rate + số mẫu, 2 mẫu/byte (mẫu đầu 4 bit thấp)
function adpcmEncode(pcm, rate) {
  const out = Buffer.alloc(12 + Math.ceil(pcm.length / 2));
  out.write('ADP1', 0, 'ascii'); out.writeUInt32LE(rate, 4); out.writeUInt32LE(pcm.length, 8);
  let pred = 0, idx = 0;
  for (let i = 0; i < pcm.length; i++) {
    let step = STEP[idx], diff = pcm[i] - pred, code = 0;
    if (diff < 0) { code = 8; diff = -diff; }
    let d = step >> 3;
    if (diff >= step) { code |= 4; diff -= step; d += step; }
    step >>= 1;
    if (diff >= step) { code |= 2; diff -= step; d += step; }
    step >>= 1;
    if (diff >= step) { code |= 1; d += step; }
    pred = Math.max(-32768, Math.min(32767, code & 8 ? pred - d : pred + d));
    idx = Math.max(0, Math.min(88, idx + IDX[code & 7]));
    const o = 12 + (i >> 1);
    out[o] = i & 1 ? out[o] | (code << 4) : code;
  }
  return out;
}

function adpcmDecode(buf) {
  const rate = buf.readUInt32LE(4), n = buf.readUInt32LE(8);
  const pcm = new Int16Array(n);
  let pred = 0, idx = 0;
  for (let i = 0; i < n; i++) {
    const b = buf[12 + (i >> 1)], code = i & 1 ? b >> 4 : b & 15;
    const step = STEP[idx]; let diff = step >> 3;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    pred = Math.max(-32768, Math.min(32767, code & 8 ? pred - diff : pred + diff));
    idx = Math.max(0, Math.min(88, idx + IDX[code & 7]));
    pcm[i] = pred;
  }
  return { rate, pcm };
}

function wavFromAdpcm(buf) {
  const { rate, pcm } = adpcmDecode(buf);
  const h = Buffer.alloc(44);
  h.write('RIFF', 0); h.writeUInt32LE(36 + pcm.length * 2, 4); h.write('WAVEfmt ', 8);
  h.writeUInt32LE(16, 16); h.writeUInt16LE(1, 20); h.writeUInt16LE(1, 22); h.writeUInt32LE(rate, 24);
  h.writeUInt32LE(rate * 2, 28); h.writeUInt16LE(2, 32); h.writeUInt16LE(16, 34); h.write('data', 36);
  h.writeUInt32LE(pcm.length * 2, 40);
  return Buffer.concat([h, Buffer.from(pcm.buffer, pcm.byteOffset, pcm.length * 2)]);
}

// Chia câu dài thành đoạn <= 180 ký tự (giới hạn của Google), ưu tiên cắt ở dấu câu rồi khoảng trắng
function chunks(text, max = 180) {
  const out = [];
  let rest = text.trim();
  while (rest.length > max) {
    const part = rest.slice(0, max);
    let cut = Math.max(part.lastIndexOf('. '), part.lastIndexOf('! '), part.lastIndexOf('? '), part.lastIndexOf('; '));
    if (cut < max / 3) cut = Math.max(part.lastIndexOf(', '), cut);
    if (cut < max / 3) cut = part.lastIndexOf(' ');
    if (cut < 1) cut = max - 1;
    out.push(rest.slice(0, cut + 1).trim());
    rest = rest.slice(cut + 1).trim();
  }
  if (rest) out.push(rest);
  return out;
}

let decoderMod = null;
async function mp3ToPcm(mp3) {
  decoderMod = decoderMod || await import('mpg123-decoder');
  const d = new decoderMod.MPEGDecoder();
  await d.ready;
  try {
    const r = d.decode(new Uint8Array(mp3));
    if (!r.samplesDecoded) throw new Error('không giải mã được MP3');
    if (r.sampleRate !== RATE) throw new Error(`tần số lạ ${r.sampleRate} Hz`);
    return r.channelData[0];
  } finally { d.free(); }
}

async function googleTts(text, lang = 'vi') {
  const parts = [];
  for (const q of chunks(text)) {
    const url = `https://translate.googleapis.com/translate_tts?ie=UTF-8&client=gtx&tl=${lang}&q=${encodeURIComponent(q)}`;
    const r = await fetch(url, { headers: { 'User-Agent': 'Mozilla/5.0' }, signal: AbortSignal.timeout(15000) });
    if (!r.ok) throw new Error(`Google TTS trả lỗi ${r.status}`);
    parts.push(await mp3ToPcm(Buffer.from(await r.arrayBuffer())));
  }
  // Ghép các đoạn (nghỉ 150 ms), thêm 100 ms im lặng đầu/cuối, chuẩn hóa đỉnh về 90 %
  const gap = Math.round(RATE * 0.15), pad = Math.round(RATE * 0.1);
  const total = pad * 2 + parts.reduce((s, p) => s + p.length, 0) + gap * (parts.length - 1);
  const f = new Float32Array(total);
  let o = pad, peak = 1e-6;
  parts.forEach((p, i) => { f.set(p, o); o += p.length + (i < parts.length - 1 ? gap : 0); });
  for (const v of f) peak = Math.max(peak, Math.abs(v));
  const g = Math.min(0.9 / peak, 4);
  const pcm = new Int16Array(total);
  for (let i = 0; i < total; i++) pcm[i] = Math.max(-32768, Math.min(32767, Math.round(f[i] * g * 32767)));
  return pcm;
}

// ---------------------------------------------------------------- tiện ích ----
const normText = (t) => String(t ?? '').replace(/\s+/g, ' ').trim();
const shaOf = (text) => crypto.createHash('sha256').update('vi|' + text).digest('hex').slice(0, 16);
const hhmmOk = (s) => typeof s === 'string' && /^([01]\d|2[0-3]):[0-5]\d$/.test(s);
const nowHHMM = (d = new Date()) => `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`;
function inQuiet(q, d = new Date()) {
  if (!q || !q.enabled || !hhmmOk(q.from) || !hhmmOk(q.to) || q.from === q.to) return false;
  const t = nowHHMM(d);
  return q.from < q.to ? t >= q.from && t < q.to : t >= q.from || t < q.to;   // khoảng qua nửa đêm
}
const fill = (tpl, vars) => normText(tpl.replace(/\{(\w+)\}/g, (_, k) => vars[k] ?? ''));

module.exports = function speaker(ctx) {
  const { app, pool, auth, wrap, createCommand, devices, audit, broadcast, canSee, devicePlace, DEVICE_TOKEN, safeEq } = ctx;
  const editor = auth('admin', 'operator');
  let settings = { ...DEFAULTS };
  const lastSaid = new Map();   // chống đọc lặp cùng một câu tự động trong dedupe_s giây

  async function migrate() {
    await pool.query(`
      CREATE TABLE IF NOT EXISTS speaker_clips (
        id         SERIAL PRIMARY KEY,
        sha        TEXT UNIQUE NOT NULL,
        title      TEXT,
        text       TEXT NOT NULL,
        audio      BYTEA NOT NULL,
        ms         INT NOT NULL,
        saved      BOOLEAN NOT NULL DEFAULT false,   -- true: câu trong thư viện; false: câu gõ nhanh / sự kiện (tự dọn)
        created_by TEXT,
        created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
        used_at    TIMESTAMPTZ NOT NULL DEFAULT now()
      );
      CREATE TABLE IF NOT EXISTS speaker_schedules (
        id         SERIAL PRIMARY KEY,
        clip_id    INT NOT NULL REFERENCES speaker_clips(id) ON DELETE CASCADE,
        at         TEXT NOT NULL,                     -- HH:MM giờ địa phương (TZ của container)
        days       SMALLINT NOT NULL DEFAULT 127,     -- bit 0 = Chủ nhật ... bit 6 = Thứ bảy
        repeat     SMALLINT NOT NULL DEFAULT 1,
        enabled    BOOLEAN NOT NULL DEFAULT true,
        last_run   DATE,
        created_by TEXT
      );
      CREATE TABLE IF NOT EXISTS speaker_rules (
        event    TEXT PRIMARY KEY,
        enabled  BOOLEAN NOT NULL,
        template TEXT NOT NULL,
        repeat   SMALLINT NOT NULL DEFAULT 1
      );
      CREATE TABLE IF NOT EXISTS speaker_log (
        id        BIGSERIAL PRIMARY KEY,
        ts        TIMESTAMPTZ NOT NULL DEFAULT now(),
        source    TEXT NOT NULL,                      -- manual | schedule | event
        text      TEXT,
        devices   TEXT[] NOT NULL DEFAULT '{}',
        status    TEXT NOT NULL,
        user_name TEXT
      );
    `);
    for (const [ev, d] of Object.entries(EVENTS))
      await pool.query('INSERT INTO speaker_rules(event, enabled, template) VALUES($1,$2,$3) ON CONFLICT DO NOTHING', [ev, d.enabled, d.template]);
    const s = await pool.query("SELECT value FROM settings WHERE key='speaker'");
    if (s.rowCount) settings = { ...DEFAULTS, ...s.rows[0].value, quiet: { ...DEFAULTS.quiet, ...(s.rows[0].value.quiet || {}) } };
    await pool.query("DELETE FROM speaker_log WHERE ts < now() - interval '90 days'");
    await pruneClips();
  }

  // Câu không lưu thư viện, không có lịch hẹn: giữ 300 câu dùng gần nhất
  const pruneClips = () => pool.query(`DELETE FROM speaker_clips WHERE NOT saved AND id NOT IN (SELECT clip_id FROM speaker_schedules)
    AND id NOT IN (SELECT id FROM speaker_clips WHERE NOT saved ORDER BY used_at DESC LIMIT 300)`);

  const pending = new Map();    // sha -> Promise (2 yêu cầu cùng câu chỉ gọi Google một lần)
  async function clipFor(textRaw, user, saved = false, title = null) {
    const text = normText(textRaw);
    if (!text || text.length > MAX_TEXT) throw Object.assign(new Error(`Câu thông báo phải từ 1 đến ${MAX_TEXT} ký tự`), { status: 400 });
    const sha = shaOf(text);
    let r = await pool.query('SELECT id, sha, title, text, ms, saved, length(audio) AS bytes FROM speaker_clips WHERE sha=$1', [sha]);
    if (!r.rowCount) {
      if (!pending.has(sha)) pending.set(sha, (async () => {
        const pcm = await googleTts(text);
        const audio = adpcmEncode(pcm, RATE);
        await pool.query(`INSERT INTO speaker_clips(sha, title, text, audio, ms, saved, created_by) VALUES($1,$2,$3,$4,$5,$6,$7)
          ON CONFLICT (sha) DO NOTHING`, [sha, title, text, audio, Math.round(pcm.length * 1000 / RATE), saved, user || null]);
      })().finally(() => pending.delete(sha)));
      const job = pending.get(sha);
      try { if (job) await job; } catch (e) {
        throw Object.assign(new Error('Không tạo được giọng đọc: ' + e.message + '. Hub cần ra được Internet (translate.googleapis.com).'), { status: 502 });
      }
      r = await pool.query('SELECT id, sha, title, text, ms, saved, length(audio) AS bytes FROM speaker_clips WHERE sha=$1', [sha]);
    }
    let c = r.rows[0];
    if (saved && (!c.saved || (title && c.title !== title)))
      c = (await pool.query('UPDATE speaker_clips SET saved=true, title=COALESCE($2, title) WHERE id=$1 RETURNING id, sha, title, text, ms, saved, length(audio) AS bytes', [c.id, title])).rows[0];
    return c;
  }

  // Loa = thiết bị chạy firmware office-speaker
  async function speakerList() {
    const r = await pool.query(`SELECT d.id, d.name, d.room_id, r.site_id,
        (SELECT data FROM telemetry t WHERE t.device_id = d.id ORDER BY ts DESC LIMIT 1) AS last_data
      FROM devices d LEFT JOIN rooms r ON r.id = d.room_id WHERE d.info->>'fw' = $1 ORDER BY d.id`, [FW]);
    return r.rows.map(d => ({ ...d, online: devices.has(d.id) }));
  }

  async function play(clip, { source, targets, chime = settings.chime, repeat = 1, user = null }) {
    const sent = [], off = [];
    for (const id of targets) {
      if (!devices.has(id)) { off.push(id); continue; }
      await createCommand(id, 'spk_play', { sha: clip.sha, bytes: clip.bytes, url: '/api/speaker/clip/' + clip.sha,
        chime: !!chime, repeat, exp: Date.now() + PLAY_TTL_MS }, user || source);
      sent.push(id);
    }
    await pool.query('UPDATE speaker_clips SET used_at=now() WHERE id=$1', [clip.id]);
    const status = !targets.length ? 'không có loa' : sent.length ? (off.length ? `đã gửi, ${off.length} loa mất kết nối` : 'đã gửi') : 'loa mất kết nối';
    const log = (await pool.query('INSERT INTO speaker_log(source, text, devices, status, user_name) VALUES($1,$2,$3,$4,$5) RETURNING *',
      [source, clip.text, sent, status, user])).rows[0];
    broadcast({ type: 'speaker_log', ...log });
    return { sent, offline: off, status, log };
  }

  function pushConfig(id) {
    if (!devices.has(id)) return Promise.resolve();
    return createCommand(id, 'spk_config', { volume: settings.volume, chime: !!settings.chime }, 'hub');
  }

  // ---------- Hẹn giờ: kiểm tra mỗi 15 giây ----------
  async function tick() {
    const d = new Date(), at = nowHHMM(d);
    const r = await pool.query(`UPDATE speaker_schedules SET last_run = current_date
      WHERE enabled AND at = $1 AND (days >> $2) & 1 = 1 AND (last_run IS NULL OR last_run < current_date)
      RETURNING id, clip_id, repeat`, [at, d.getDay()]);
    if (!r.rowCount) return;
    const spk = (await speakerList()).map(s => s.id);
    for (const s of r.rows) {
      const c = (await pool.query('SELECT id, sha, text, length(audio) AS bytes FROM speaker_clips WHERE id=$1', [s.clip_id])).rows[0];
      if (!c) continue;
      if (inQuiet(settings.quiet, d)) {
        await pool.query("INSERT INTO speaker_log(source, text, status) VALUES('schedule', $1, 'bỏ qua: giờ im lặng')", [c.text]);
        continue;
      }
      await play(c, { source: 'schedule', targets: spk, repeat: s.repeat });
    }
  }
  setInterval(() => tick().catch(e => console.error('[speaker] hẹn giờ:', e.message)), 15000);

  // ---------- Sự kiện khu tắm -> đọc ra loa ----------
  async function onEvent(devId, event, vars = {}) {
    try {
      const rule = (await pool.query('SELECT * FROM speaker_rules WHERE event=$1', [event])).rows[0];
      if (!rule || !rule.enabled) return;
      const pl = await devicePlace(devId);
      const text = fill(rule.template, { phong: pl.room_name || pl.device_name || devId, khu: pl.area || '', site: pl.site_name || '', ...vars });
      if (!text) return;
      const key = text, last = lastSaid.get(key) || 0;
      if (Date.now() - last < (settings.dedupe_s || 0) * 1000) return;
      lastSaid.set(key, Date.now());
      // Loa gắn vào một site chỉ đọc sự kiện của site đó; loa chưa gắn phòng đọc mọi sự kiện
      const targets = (await speakerList()).filter(s => !s.site_id || !pl.site_id || s.site_id === pl.site_id).map(s => s.id);
      if (!targets.length) return;
      if (inQuiet(settings.quiet)) {
        await pool.query("INSERT INTO speaker_log(source, text, status) VALUES('event', $1, 'bỏ qua: giờ im lặng')", [text]);
        return;
      }
      const clip = await clipFor(text, null);
      await play(clip, { source: 'event', targets, repeat: rule.repeat });
    } catch (e) { console.error('[speaker] sự kiện', event, e.message); }
  }

  // ---------- API ----------
  const fail = (res, e) => res.status(e.status || 500).json({ error: e.message });

  app.get('/api/speaker', auth(), wrap(async (req, res) => {
    const [clips, sch, rules, log] = await Promise.all([
      pool.query('SELECT id, sha, title, text, ms, length(audio) AS bytes, created_by, created_at FROM speaker_clips WHERE saved ORDER BY title NULLS LAST, id'),
      pool.query(`SELECT s.*, c.title, c.text FROM speaker_schedules s JOIN speaker_clips c ON c.id = s.clip_id ORDER BY s.at, s.id`),
      pool.query('SELECT * FROM speaker_rules'),
      pool.query('SELECT * FROM speaker_log ORDER BY id DESC LIMIT 40'),
    ]);
    const spk = (await speakerList()).filter(s => canSee(req.user, s.id));
    res.json({ settings, speakers: spk, clips: clips.rows, schedules: sch.rows,
      rules: rules.rows.filter(r => EVENTS[r.event]).map(r => ({ ...r, name: EVENTS[r.event].name, default_template: EVENTS[r.event].template }))
        .sort((a, b) => Object.keys(EVENTS).indexOf(a.event) - Object.keys(EVENTS).indexOf(b.event)),
      log: log.rows, quiet_now: inQuiet(settings.quiet) });
  }));

  app.post('/api/speaker/clips', editor, wrap(async (req, res) => {
    const title = normText(req.body?.title).slice(0, 80) || null;
    try {
      const c = await clipFor(req.body?.text, req.user.username, true, title);
      audit(req.user.username, 'speaker_clip', `${c.title || ''}: ${c.text}`, req.ip);
      res.json(c);
    } catch (e) { fail(res, e); }
  }));

  app.delete('/api/speaker/clips/:id', editor, wrap(async (req, res) => {
    const id = parseInt(req.params.id);
    const s = await pool.query('SELECT count(*)::int AS n FROM speaker_schedules WHERE clip_id=$1', [id]);
    if (s.rows[0].n) return res.status(409).json({ error: `Câu này đang có ${s.rows[0].n} lịch hẹn, hãy xóa lịch trước` });
    await pool.query('UPDATE speaker_clips SET saved=false WHERE id=$1', [id]);
    audit(req.user.username, 'speaker_clip_delete', String(id), req.ip);
    res.json({ ok: true });
  }));

  // Nghe thử trên trình duyệt (WAV)
  app.get('/api/speaker/clips/:id/audio.wav', auth(), wrap(async (req, res) => {
    const r = await pool.query('SELECT audio FROM speaker_clips WHERE id=$1', [parseInt(req.params.id)]);
    if (!r.rowCount) return res.status(404).end();
    res.set({ 'Content-Type': 'audio/wav', 'Cache-Control': 'private, max-age=86400' }).send(wavFromAdpcm(r.rows[0].audio));
  }));

  // Loa tải âm thanh: id + token thiết bị trên query (giống WebSocket thiết bị)
  app.get('/api/speaker/clip/:sha', wrap(async (req, res) => {
    const id = String(req.query.id || '');
    if (!/^[\w.-]{1,64}$/.test(id) || !DEVICE_TOKEN || !safeEq(String(req.query.token || ''), DEVICE_TOKEN)) return res.status(401).end();
    if (!/^[0-9a-f]{16}$/.test(req.params.sha)) return res.status(400).end();
    const r = await pool.query('SELECT audio FROM speaker_clips WHERE sha=$1', [req.params.sha]);
    if (!r.rowCount) return res.status(404).end();
    res.set({ 'Content-Type': 'application/octet-stream', 'Cache-Control': 'no-store' }).send(r.rows[0].audio);
  }));

  app.post('/api/speaker/play', editor, wrap(async (req, res) => {
    const b = req.body || {};
    const repeat = Number.isInteger(b.repeat) && b.repeat >= 1 && b.repeat <= 3 ? b.repeat : 1;
    let clip;
    try {
      if (Number.isInteger(b.clip_id)) {
        clip = (await pool.query('SELECT id, sha, text, length(audio) AS bytes FROM speaker_clips WHERE id=$1', [b.clip_id])).rows[0];
        if (!clip) return res.status(404).json({ error: 'Không có câu thông báo này' });
      } else clip = await clipFor(b.text, req.user.username);
    } catch (e) { return fail(res, e); }
    const mine = (await speakerList()).filter(s => canSee(req.user, s.id)).map(s => s.id);
    const targets = Array.isArray(b.devices) && b.devices.length ? mine.filter(id => b.devices.includes(id)) : mine;
    const r = await play(clip, { source: 'manual', targets, chime: typeof b.chime === 'boolean' ? b.chime : settings.chime, repeat, user: req.user.username });
    audit(req.user.username, 'speaker_play', `${targets.join(',')}: ${clip.text}`, req.ip);
    res.json(r);
  }));

  app.post('/api/speaker/stop', editor, wrap(async (req, res) => {
    const spk = (await speakerList()).filter(s => s.online && canSee(req.user, s.id));
    for (const s of spk) await createCommand(s.id, 'spk_stop', {}, req.user.username);
    res.json({ ok: true, n: spk.length });
  }));

  app.post('/api/speaker/test', editor, wrap(async (req, res) => {
    const spk = (await speakerList()).filter(s => s.online && canSee(req.user, s.id));
    for (const s of spk) await createCommand(s.id, 'spk_test', {}, req.user.username);
    res.json({ ok: true, n: spk.length });
  }));

  app.put('/api/speaker/settings', editor, wrap(async (req, res) => {
    const b = req.body || {}, n = { ...settings, quiet: { ...settings.quiet } };
    if (b.volume !== undefined) { if (!Number.isInteger(b.volume) || b.volume < 0 || b.volume > 100) return res.status(400).json({ error: 'Âm lượng 0–100' }); n.volume = b.volume; }
    if (b.chime !== undefined) n.chime = !!b.chime;
    if (b.dedupe_s !== undefined) { if (!Number.isInteger(b.dedupe_s) || b.dedupe_s < 0 || b.dedupe_s > 3600) return res.status(400).json({ error: 'Chống lặp 0–3600 giây' }); n.dedupe_s = b.dedupe_s; }
    if (b.quiet) {
      const q = b.quiet;
      if (q.from !== undefined && !hhmmOk(q.from) || q.to !== undefined && !hhmmOk(q.to)) return res.status(400).json({ error: 'Giờ im lặng dạng HH:MM' });
      Object.assign(n.quiet, { enabled: q.enabled === undefined ? n.quiet.enabled : !!q.enabled, from: q.from ?? n.quiet.from, to: q.to ?? n.quiet.to });
    }
    settings = n;
    await pool.query("INSERT INTO settings(key, value) VALUES('speaker', $1) ON CONFLICT (key) DO UPDATE SET value = EXCLUDED.value", [settings]);
    for (const s of await speakerList()) await pushConfig(s.id);
    audit(req.user.username, 'speaker_settings', JSON.stringify(settings), req.ip);
    res.json(settings);
  }));

  const schedBody = (b) => {
    const out = {};
    if (b.clip_id !== undefined) { if (!Number.isInteger(b.clip_id)) return null; out.clip_id = b.clip_id; }
    if (b.at !== undefined) { if (!hhmmOk(b.at)) return null; out.at = b.at; }
    if (b.days !== undefined) { if (!Number.isInteger(b.days) || b.days < 1 || b.days > 127) return null; out.days = b.days; }
    if (b.repeat !== undefined) { if (!Number.isInteger(b.repeat) || b.repeat < 1 || b.repeat > 3) return null; out.repeat = b.repeat; }
    if (b.enabled !== undefined) out.enabled = !!b.enabled;
    return out;
  };
  app.post('/api/speaker/schedules', editor, wrap(async (req, res) => {
    const s = schedBody(req.body || {});
    if (!s || s.clip_id === undefined || !s.at) return res.status(400).json({ error: 'Chọn câu thông báo và giờ phát (HH:MM)' });
    const c = await pool.query('SELECT 1 FROM speaker_clips WHERE id=$1 AND saved', [s.clip_id]);
    if (!c.rowCount) return res.status(404).json({ error: 'Không có câu thông báo này trong thư viện' });
    // Tạo lịch cho giờ đã qua hôm nay: đánh dấu đã chạy để không phát ngay
    const r = await pool.query(`INSERT INTO speaker_schedules(clip_id, at, days, repeat, enabled, created_by, last_run)
      VALUES($1,$2,$3,$4,$5,$6, CASE WHEN $2 <= to_char(now(),'HH24:MI') THEN current_date END) RETURNING *`,
      [s.clip_id, s.at, s.days ?? 127, s.repeat ?? 1, s.enabled ?? true, req.user.username]);
    audit(req.user.username, 'speaker_schedule', JSON.stringify(r.rows[0]), req.ip);
    res.json(r.rows[0]);
  }));
  app.put('/api/speaker/schedules/:id', editor, wrap(async (req, res) => {
    const s = schedBody(req.body || {});
    if (!s || !Object.keys(s).length) return res.status(400).json({ error: 'Tham số không hợp lệ' });
    const keys = Object.keys(s);
    const r = await pool.query(`UPDATE speaker_schedules SET ${keys.map((k, i) => `${k}=$${i + 2}`).join(', ')}
      ${s.at ? ", last_run = CASE WHEN $" + (keys.indexOf('at') + 2) + " <= to_char(now(),'HH24:MI') THEN current_date END" : ''}
      WHERE id=$1 RETURNING *`, [parseInt(req.params.id), ...keys.map(k => s[k])]);
    if (!r.rowCount) return res.status(404).json({ error: 'Không có lịch này' });
    audit(req.user.username, 'speaker_schedule', JSON.stringify(r.rows[0]), req.ip);
    res.json(r.rows[0]);
  }));
  app.delete('/api/speaker/schedules/:id', editor, wrap(async (req, res) => {
    await pool.query('DELETE FROM speaker_schedules WHERE id=$1', [parseInt(req.params.id)]);
    audit(req.user.username, 'speaker_schedule_delete', req.params.id, req.ip);
    res.json({ ok: true });
  }));

  app.put('/api/speaker/rules/:event', editor, wrap(async (req, res) => {
    const ev = req.params.event, b = req.body || {};
    if (!EVENTS[ev]) return res.status(404).json({ error: 'Không có sự kiện này' });
    const tpl = b.template === undefined ? undefined : normText(b.template);
    if (tpl !== undefined && (!tpl || tpl.length > 200)) return res.status(400).json({ error: 'Câu đọc 1–200 ký tự' });
    if (b.repeat !== undefined && !(Number.isInteger(b.repeat) && b.repeat >= 1 && b.repeat <= 3)) return res.status(400).json({ error: 'Số lần đọc 1–3' });
    const r = await pool.query(`UPDATE speaker_rules SET enabled=COALESCE($2, enabled), template=COALESCE($3, template), repeat=COALESCE($4, repeat)
      WHERE event=$1 RETURNING *`, [ev, typeof b.enabled === 'boolean' ? b.enabled : null, tpl ?? null, b.repeat ?? null]);
    audit(req.user.username, 'speaker_rule', JSON.stringify(r.rows[0]), req.ip);
    res.json(r.rows[0]);
  }));

  return { migrate, onEvent, pushConfig, FW, _test: { adpcmEncode, adpcmDecode, chunks, inQuiet, fill } };
};
