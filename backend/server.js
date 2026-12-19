const express = require('express');
const http = require('http');
const crypto = require('crypto');
const bcrypt = require('bcryptjs');
const jwt = require('jsonwebtoken');
const { WebSocketServer } = require('ws');
const { Pool, types } = require('pg');
const webpush = require('web-push');
types.setTypeParser(20, (v) => parseInt(v, 10)); // BIGSERIAL -> số (firmware cần id dạng số)

const PORT = 3000;
const DEVICE_TOKEN = process.env.DEVICE_TOKEN || '';
const COOKIE = 'hub_session';
const SESSION_HOURS = 12;
const REMEMBER_DAYS = 30;          // app PWA trên điện thoại: "Ghi nhớ đăng nhập"
const NOTIFY_KINDS = ['stall_fail', 'session', 'door', 'soap', 'device'];
const ROLES = ['admin', 'operator', 'viewer'];

let JWT_SECRET = process.env.JWT_SECRET || '';
if (JWT_SECRET.length < 16) {
  JWT_SECRET = crypto.randomBytes(32).toString('hex');
  console.warn('[!] JWT_SECRET chưa đặt (hoặc quá ngắn): dùng khóa ngẫu nhiên, phiên đăng nhập sẽ mất khi restart.');
}

// Múi giờ của phiên DB theo TZ của container (mặc định Asia/Ho_Chi_Minh): "hôm nay" và lọc theo ngày tính theo giờ Việt Nam
const pool = new Pool({ connectionString: process.env.DATABASE_URL,
  options: /^[A-Za-z_\/+-]+$/.test(process.env.TZ || '') ? `-c timezone=${process.env.TZ}` : undefined });
const app = express();
app.set('trust proxy', true); // backend chỉ nhận request qua nginx
app.use(express.json({ limit: '20kb' }));

const devices = new Map();   // deviceId -> ws (ESP32 online)
const uiClients = new Set(); // ws của trình duyệt (mỗi ws có .user)

// ---------- Tiện ích ----------
const wrap = (fn) => (req, res, next) => Promise.resolve(fn(req, res, next)).catch(next);
const parseCookies = (h) => Object.fromEntries((h || '').split(';').map(s => s.trim()).filter(Boolean).map(s => {
  const i = s.indexOf('='); return [s.slice(0, i), decodeURIComponent(s.slice(i + 1))];
}));
const safeEq = (a, b) => {
  const x = Buffer.from(String(a)), y = Buffer.from(String(b));
  return x.length === y.length && crypto.timingSafeEqual(x, y);
};
const audit = (username, action, detail, ip) =>
  pool.query('INSERT INTO audit_log(username, action, detail, ip) VALUES($1,$2,$3,$4)',
    [username || null, action, detail || null, ip || null]).catch(e => console.error('[audit]', e.message));

const DUMMY_HASH = bcrypt.hashSync('khong-ai-biet-mat-khau-nay', 10);

// ---------- Xác thực / phân quyền ----------
async function userFromToken(token) {
  if (!token) return null;
  let p; try { p = jwt.verify(token, JWT_SECRET); } catch { return null; }
  const r = await pool.query('SELECT id, username, email, full_name, role, active, token_version FROM users WHERE id=$1', [p.uid]);
  const u = r.rows[0];
  if (!u || !u.active || u.token_version !== p.tv) return null;
  if (u.role === 'admin') { u.devices = null; u.sites = null; } // null = toàn quyền
  else {
    // Thiết bị được xem = thiết bị gán riêng + mọi thiết bị nằm trong các site được phân quyền
    const d = await pool.query(`
      SELECT device_id FROM user_devices WHERE user_id=$1
      UNION SELECT d.id FROM user_sites us JOIN rooms r ON r.site_id = us.site_id JOIN devices d ON d.room_id = r.id WHERE us.user_id=$1`, [u.id]);
    u.devices = new Set(d.rows.map(x => x.device_id));
    const s = await pool.query('SELECT site_id FROM user_sites WHERE user_id=$1', [u.id]);
    u.sites = new Set(s.rows.map(x => x.site_id));
  }
  return u;
}
const canSee = (u, dev) => u.devices === null || u.devices.has(dev);
const canSeeSite = (u, site) => u.sites === null || u.sites.has(site);

const auth = (...roles) => wrap(async (req, res, next) => {
  const u = await userFromToken(parseCookies(req.headers.cookie)[COOKIE]);
  if (!u) return res.status(401).json({ error: 'Chưa đăng nhập hoặc phiên đã hết hạn' });
  if (roles.length && !roles.includes(u.role)) return res.status(403).json({ error: 'Không đủ quyền' });
  req.user = u; next();
});

function setSession(req, res, u, remember = false) {
  const hours = remember ? REMEMBER_DAYS * 24 : SESSION_HOURS;
  const token = jwt.sign({ uid: u.id, tv: u.token_version }, JWT_SECRET, { expiresIn: hours + 'h' });
  res.cookie(COOKIE, token, { httpOnly: true, sameSite: 'strict', secure: req.secure, maxAge: hours * 3600e3, path: '/' });
}

// Chặn dò mật khẩu: 5 lần sai -> khóa 5 phút (theo IP + tên đăng nhập)
const fails = new Map();
setInterval(() => { const n = Date.now(); for (const [k, v] of fails) if (v.until < n && v.n === 0) fails.delete(k); }, 600e3);

const passOk = (p) => typeof p === 'string' && p.length >= 8 && p.length <= 128;
const nameOk = (n) => typeof n === 'string' && /^[a-zA-Z0-9_.-]{3,32}$/.test(n);
// Email (tùy chọn) dùng để đăng nhập thay tên đăng nhập; họ tên hiển thị của người dùng email đó
const emailOk = (e) => typeof e === 'string' && e.length <= 254 && /^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(e);
const normEmail = (e) => String(e ?? '').trim().toLowerCase();
const normFullName = (n) => String(n ?? '').trim().replace(/\s+/g, ' ').slice(0, 64);

// ---------- Realtime tới trình duyệt ----------
const broadcast = (obj, deviceId) => {
  const s = JSON.stringify(obj);
  for (const c of uiClients) {
    if (c.readyState !== 1) continue;
    if (deviceId && !canSee(c.user, deviceId)) continue;
    c.send(s);
  }
};
const kickUser = (uid) => { for (const c of uiClients) if (c.user.id === uid) c.close(4001, 'reauth'); };
// Phân quyền theo site thay đổi (gán thiết bị/phòng/site): cập nhật lại quyền của các kết nối trình duyệt đang mở
const refreshUiPerms = () => { for (const c of uiClients) userFromToken(c.token).then(u => { if (u) c.user = u; else c.close(4001, 'reauth'); }).catch(() => {}); };

// ---------- Gửi lệnh xuống ESP32 ----------
async function deliver(row) {
  // Loa văn phòng: thông báo quá hạn (loa mất mạng lâu) thì bỏ, không phát muộn
  if (row.command === 'spk_play' && row.payload && row.payload.exp < Date.now()) {
    await pool.query("UPDATE commands SET status='expired' WHERE id=$1", [row.id]);
    broadcast({ type: 'command_update', id: row.id, device_id: row.device_id, status: 'expired' }, row.device_id);
    return false;
  }
  const ws = devices.get(row.device_id);
  if (!ws || ws.readyState !== 1) return false;
  ws.send(JSON.stringify({ type: 'command', id: row.id, command: row.command, payload: row.payload }));
  await pool.query("UPDATE commands SET status='sent', sent_at=now() WHERE id=$1", [row.id]);
  broadcast({ type: 'command_update', id: row.id, device_id: row.device_id, status: 'sent' }, row.device_id);
  return true;
}

async function createCommand(deviceId, command, payload, username) {
  const r = await pool.query(
    'INSERT INTO commands(device_id, command, payload, user_name) VALUES($1,$2,$3,$4) RETURNING *',
    [deviceId, command, payload, username]);
  const row = r.rows[0];
  broadcast({ type: 'command_update', id: row.id, device_id: deviceId, command, payload, status: 'pending' }, deviceId);
  await deliver(row);
  return row;
}

// Danh sách lệnh cho phép + kiểm tra tham số
const int = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;
const COMMANDS = {
  rgb:      (p) => int(p.r, 0, 255) && int(p.g, 0, 255) && int(p.b, 0, 255) ? { r: p.r, g: p.g, b: p.b } : null,
  interval: (p) => int(p.ms, 500, 600000) ? { ms: p.ms } : null,
  reboot:   () => ({}),
  // demo shower-control
  shower_target: (p) => typeof p.liters === 'number' && p.liters >= 1 && p.liters <= 500 ? { liters: Math.round(p.liters * 10) / 10 } : null,
  shower_reset:  (p) => p.stall === undefined ? { stall: 0 } : int(p.stall, 0, 30) ? { stall: p.stall } : null,
  shower_door:   (p) => typeof p.uid === 'string' && /^[0-9A-Fa-f]{4,20}$/.test(p.uid) && (p.door === undefined || int(p.door, 1, 2))
    ? { uid: p.uid.toUpperCase(), door: p.door || 1 } : null,  // mô phỏng quẹt thẻ cửa sạch
  // bộ trung tâm S3 (demo 07): cửa khu sạch + trạm xà phòng
  door_open:     (p) => int(p.door ?? 1, 1, 2) ? { door: p.door ?? 1 } : null,
  door_mode:     (p) => int(p.door ?? 1, 1, 2) && ['auto', 'open', 'locked'].includes(p.mode) ? { door: p.door ?? 1, mode: p.mode } : null,
  soap_prime:    (p) => int(p.station ?? 0, 0, 30) && int(p.s ?? 5, 1, 30) ? { station: p.station ?? 0, s: p.s ?? 5 } : null,
  // chu kỳ nhóm (không dùng thẻ): mở cưỡng bức, xóa lỗi ô, hủy chu kỳ, giả lập cảm biến khi thử
  group_release: (p) => int(p.door ?? 1, 1, 2) ? { door: p.door ?? 1 } : null,
  group_clear:   (p) => int(p.door ?? 1, 1, 2) && int(p.stall ?? 0, 0, 30) ? { door: p.door ?? 1, stall: p.stall ?? 0 } : null,
  group_reset:   (p) => int(p.door ?? 1, 1, 2) ? { door: p.door ?? 1 } : null,
  group_sim:     (p) => int(p.door ?? 1, 1, 2) && ['c1', 'out'].includes(p.sensor) ? { door: p.door ?? 1, sensor: p.sensor } : null,
  node_setup:    (p) => {   // cài phần cứng từng node C3 qua S3 (số ô mới, nhóm, mức radar, xung/lít, phao)
    if (!int(p.node, 1, 30)) return null;
    const out = { node: p.node };
    if (p.new_node !== undefined) { if (!int(p.new_node, 1, 30)) return null; if (p.new_node !== p.node) out.new_node = p.new_node; }
    if (p.group !== undefined) { if (!int(p.group, 1, 2)) return null; out.group = p.group; }
    for (const k of ['radar_high', 'level_gnd_low']) {
      if (p[k] === undefined) continue;
      if (typeof p[k] !== 'boolean') return null;
      out[k] = p[k];
    }
    if (p.pulses_per_l !== undefined) {
      if (typeof p.pulses_per_l !== 'number' || !(p.pulses_per_l >= 50 && p.pulses_per_l <= 5000)) return null;
      out.pulses_per_l = Math.round(p.pulses_per_l * 10) / 10;
    }
    // radar RD-03 nối UART: cổng gần/xa (0-15, mỗi cổng 0,7 m), độ nhạy 1-10, thời gian giữ (s), hiệu chỉnh nền
    for (const [k, lo, hi] of [['radar_min_gate', 0, 15], ['radar_max_gate', 0, 15], ['radar_sens', 1, 10], ['radar_delay_s', 0, 254]]) {
      if (p[k] === undefined) continue;
      if (!int(p[k], lo, hi)) return null;
      out[k] = p[k];
    }
    if (out.radar_min_gate !== undefined && out.radar_max_gate !== undefined && out.radar_min_gate > out.radar_max_gate) return null;
    if (p.radar_action !== undefined) { if (!['calib', 'factory'].includes(p.radar_action)) return null; out.radar_action = p.radar_action; }
    return Object.keys(out).length > 1 ? out : null;
  },
  // loa thông báo văn phòng (demo 08); phát câu thông báo qua /api/speaker/play
  spk_stop:   () => ({}),
  spk_test:   () => ({}),
  spk_config: (p) => {
    const out = {};
    if (p.volume !== undefined) { if (!int(p.volume, 0, 100)) return null; out.volume = p.volume; }
    if (p.chime !== undefined) { if (typeof p.chime !== 'boolean') return null; out.chime = p.chime; }
    if (p.amp_warm_ms !== undefined) { if (!int(p.amp_warm_ms, 0, 3000)) return null; out.amp_warm_ms = p.amp_warm_ms; }
    if (p.amp_hold_s !== undefined) { if (!int(p.amp_hold_s, 0, 600)) return null; out.amp_hold_s = p.amp_hold_s; }
    return Object.keys(out).length ? out : null;
  },
  shower_config: (p) => {   // mốc thời gian ô tắm (giây); gửi mục nào thì đổi mục đó
    const LIM = { target_s: [1, 500], nopres_s: [0.5, 60], session_end_s: [5, 600], fail_repeat_s: [3, 120], card_repeat_s: [3, 120], door_valid_s: [60, 7200],
      // bộ trung tâm S3 + node C3
      target_l: [1, 200], valve_mode: [0, 1], offline_accept: [0, 1], door_open_s: [1, 30], door_alarm_s: [0, 600],
      soap_required: [0, 1], soap_valid_s: [60, 7200], spray_s: [3, 120], soap_min_s: [1, 60], soap_arm_s: [5, 120], walk_s: [3, 120], flow_err_s: [0, 255], volume: [10, 100],
      // chu kỳ nhóm + cảm biến C2 (bản không thẻ)
      grp_countdown_s: [10, 3600], grp_gap_s: [10, 1800], grp_need_pass: [0, 1], grp_out_count: [0, 1], grp_release_s: [10, 3600],
      c2_enabled: [0, 1], c2_hold_s: [1, 60], c2_off1_from: [0, 2359], c2_off1_to: [0, 2359], c2_off2_from: [0, 2359], c2_off2_to: [0, 2359],
      utc_offset_h: [-12, 14] };
    const out = {};
    for (const [k, [lo, hi]] of Object.entries(LIM)) {
      if (p[k] === undefined) continue;
      if (typeof p[k] !== 'number' || !Number.isFinite(p[k]) || p[k] < lo || p[k] > hi) return null;
      if (k.startsWith('c2_off') && (!Number.isInteger(p[k]) || p[k] % 100 > 59)) return null;   // giờ phút HHMM
      out[k] = Math.round(p[k] * 10) / 10;
    }
    return Object.keys(out).length ? out : null;
  },
};

// ---------- API: xác thực ----------
app.get('/api/health', (_, res) => res.json({ ok: true }));

app.post('/api/auth/login', wrap(async (req, res) => {
  const { username = '', password = '', remember = false } = req.body || {};
  const key = req.ip + '|' + String(username).toLowerCase();
  const f = fails.get(key);
  if (f && f.until > Date.now()) {
    return res.status(429).json({ error: `Thử sai quá nhiều lần, hãy thử lại sau ${Math.ceil((f.until - Date.now()) / 60000)} phút` });
  }
  // Ô đăng nhập nhận tên đăng nhập hoặc email (tên đăng nhập không chứa @ nên không trùng nhau)
  const login = String(username).trim();
  const r = await pool.query(login.includes('@')
    ? 'SELECT * FROM users WHERE lower(email)=lower($1)'
    : 'SELECT * FROM users WHERE lower(username)=lower($1)', [login]);
  const u = r.rows[0];
  const ok = await bcrypt.compare(String(password), u ? u.password_hash : DUMMY_HASH);
  if (!u || !ok || !u.active) {
    const cur = fails.get(key) || { n: 0, until: 0 };
    cur.n++;
    if (cur.n >= 5) { cur.until = Date.now() + 5 * 60e3; cur.n = 0; }
    fails.set(key, cur);
    audit(String(username).slice(0, 32), 'login_failed', null, req.ip);
    return res.status(401).json({ error: 'Sai tên đăng nhập/email hoặc mật khẩu' });
  }
  fails.delete(key);
  await pool.query('UPDATE users SET last_login=now() WHERE id=$1', [u.id]);
  setSession(req, res, u, remember === true);
  audit(u.username, 'login', remember === true ? 'ghi nhớ 30 ngày' : null, req.ip);
  res.json({ id: u.id, username: u.username, email: u.email, full_name: u.full_name, role: u.role });
}));

app.post('/api/auth/logout', (req, res) => {
  res.clearCookie(COOKIE, { path: '/' });
  res.json({ ok: true });
});

app.get('/api/auth/me', auth(), wrap(async (req, res) => {
  const { id, username, email, full_name, role } = req.user;
  const k = await pool.query('SELECT notify_kinds FROM users WHERE id=$1', [id]);
  res.json({ id, username, email, full_name, role, notify_kinds: k.rows[0].notify_kinds });
}));

app.post('/api/auth/password', auth(), wrap(async (req, res) => {
  const { old: oldPass, new: newPass } = req.body || {};
  if (!passOk(newPass)) return res.status(400).json({ error: 'Mật khẩu mới phải từ 8 đến 128 ký tự' });
  const r = await pool.query('SELECT * FROM users WHERE id=$1', [req.user.id]);
  if (!(await bcrypt.compare(String(oldPass || ''), r.rows[0].password_hash)))
    return res.status(400).json({ error: 'Mật khẩu hiện tại không đúng' });
  const up = await pool.query(
    'UPDATE users SET password_hash=$2, token_version=token_version+1 WHERE id=$1 RETURNING id, token_version',
    [req.user.id, await bcrypt.hash(newPass, 10)]);
  kickUser(req.user.id);
  setSession(req, res, up.rows[0]); // giữ phiên hiện tại, các phiên khác bị vô hiệu
  audit(req.user.username, 'change_password', null, req.ip);
  res.json({ ok: true });
}));

// ---------- API: giám sát & điều khiển ----------
app.get('/api/devices', auth(), wrap(async (req, res) => {
  const u = req.user;
  const r = await pool.query(`
    SELECT d.id, d.name, d.info, d.last_seen, d.room_id,
      (SELECT data FROM telemetry t WHERE t.device_id = d.id ORDER BY ts DESC LIMIT 1) AS last_data
    FROM devices d
    WHERE ($1::text[] IS NULL OR d.id = ANY($1))
    ORDER BY d.id`, [u.devices === null ? null : [...u.devices]]);
  res.json(r.rows.map(d => ({ ...d, online: devices.has(d.id) })));
}));

app.get('/api/telemetry', auth(), wrap(async (req, res) => {
  const dev = String(req.query.device || '');
  if (!canSee(req.user, dev)) return res.status(403).json({ error: 'Không có quyền với thiết bị này' });
  const limit = Math.min(parseInt(req.query.limit) || 100, 1000);
  const r = await pool.query('SELECT data, ts FROM telemetry WHERE device_id=$1 ORDER BY ts DESC LIMIT $2', [dev, limit]);
  res.json(r.rows.reverse());
}));

app.get('/api/commands', auth(), wrap(async (req, res) => {
  const dev = String(req.query.device || '');
  if (!canSee(req.user, dev)) return res.status(403).json({ error: 'Không có quyền với thiết bị này' });
  const r = await pool.query('SELECT * FROM commands WHERE device_id=$1 ORDER BY id DESC LIMIT 30', [dev]);
  res.json(r.rows);
}));

app.post('/api/command', auth('admin', 'operator'), wrap(async (req, res) => {
  const { device_id, command, payload } = req.body || {};
  if (!device_id || !COMMANDS[command]) return res.status(400).json({ error: 'Lệnh không hợp lệ' });
  if (!canSee(req.user, device_id)) return res.status(403).json({ error: 'Không có quyền với thiết bị này' });
  const clean = COMMANDS[command](payload || {});
  if (!clean) return res.status(400).json({ error: 'Tham số không hợp lệ' });
  const ex = await pool.query('SELECT 1 FROM devices WHERE id=$1', [device_id]);
  if (!ex.rowCount) return res.status(404).json({ error: 'Thiết bị không tồn tại' });
  const row = await createCommand(device_id, command, clean, req.user.username);
  audit(req.user.username, 'command', `${device_id}: ${command} ${JSON.stringify(clean)}`, req.ip);
  res.json(row);
}));

// ---------- API: quản trị (chỉ admin) ----------
const admin = auth('admin');

async function setUserSites(client, uid, list) {
  await client.query('DELETE FROM user_sites WHERE user_id=$1', [uid]);
  const ids = [...new Set(list.map(Number).filter(Number.isInteger))].slice(0, 500);
  if (ids.length) await client.query('INSERT INTO user_sites(user_id, site_id) SELECT $1, id FROM sites WHERE id = ANY($2)', [uid, ids]);
}

async function setUserDevices(client, uid, list) {
  await client.query('DELETE FROM user_devices WHERE user_id=$1', [uid]);
  for (const d of [...new Set(list)].slice(0, 500)) {
    await client.query('INSERT INTO devices(id) VALUES($1) ON CONFLICT DO NOTHING', [String(d)]);
    await client.query('INSERT INTO user_devices(user_id, device_id) VALUES($1,$2)', [uid, String(d)]);
  }
}

app.get('/api/admin/users', admin, wrap(async (_, res) => {
  const r = await pool.query(`
    SELECT u.id, u.username, u.email, u.full_name, u.role, u.active, u.created_at, u.last_login,
      COALESCE(array_agg(DISTINCT ud.device_id) FILTER (WHERE ud.device_id IS NOT NULL), '{}') AS devices,
      COALESCE(array_agg(DISTINCT us.site_id) FILTER (WHERE us.site_id IS NOT NULL), '{}') AS sites
    FROM users u LEFT JOIN user_devices ud ON ud.user_id = u.id LEFT JOIN user_sites us ON us.user_id = u.id
    GROUP BY u.id ORDER BY u.id`);
  res.json(r.rows);
}));

app.post('/api/admin/users', admin, wrap(async (req, res) => {
  const { username, password, role, devices: devs = [], sites: sts = [] } = req.body || {};
  const email = normEmail(req.body?.email), fullName = normFullName(req.body?.full_name);
  if (!nameOk(username)) return res.status(400).json({ error: 'Tên đăng nhập 3-32 ký tự: chữ, số, _ . -' });
  if (email && !emailOk(email)) return res.status(400).json({ error: 'Email không hợp lệ' });
  if (!passOk(password)) return res.status(400).json({ error: 'Mật khẩu phải từ 8 đến 128 ký tự' });
  if (!ROLES.includes(role)) return res.status(400).json({ error: 'Vai trò không hợp lệ' });
  if (!Array.isArray(devs) || !Array.isArray(sts)) return res.status(400).json({ error: 'Danh sách thiết bị / site không hợp lệ' });
  const client = await pool.connect();
  try {
    await client.query('BEGIN');
    const ex = await client.query('SELECT 1 FROM users WHERE lower(username)=lower($1)', [username]);
    if (ex.rowCount) { await client.query('ROLLBACK'); return res.status(409).json({ error: 'Tên đăng nhập đã tồn tại' }); }
    if (email && (await client.query('SELECT 1 FROM users WHERE lower(email)=$1', [email])).rowCount) {
      await client.query('ROLLBACK'); return res.status(409).json({ error: 'Email đã được dùng cho tài khoản khác' });
    }
    const r = await client.query('INSERT INTO users(username, password_hash, role, email, full_name) VALUES($1,$2,$3,$4,$5) RETURNING id',
      [username, await bcrypt.hash(password, 10), role, email || null, fullName || null]);
    if (role !== 'admin') { await setUserDevices(client, r.rows[0].id, devs); await setUserSites(client, r.rows[0].id, sts); }
    await client.query('COMMIT');
    audit(req.user.username, 'user_create', `${username} (${role})${email ? ' ' + email : ''}`, req.ip);
    res.json({ ok: true, id: r.rows[0].id });
  } catch (e) { await client.query('ROLLBACK'); throw e; } finally { client.release(); }
}));

async function otherActiveAdmins(excludeId) {
  const r = await pool.query("SELECT count(*)::int AS n FROM users WHERE role='admin' AND active AND id<>$1", [excludeId]);
  return r.rows[0].n;
}

app.patch('/api/admin/users/:id', admin, wrap(async (req, res) => {
  const id = parseInt(req.params.id);
  const t = (await pool.query('SELECT * FROM users WHERE id=$1', [id])).rows[0];
  if (!t) return res.status(404).json({ error: 'Không tìm thấy người dùng' });
  const { role = t.role, active = t.active, password, devices: devs, sites: sts } = req.body || {};
  const email = req.body?.email !== undefined ? normEmail(req.body.email) : (t.email || '');
  const fullName = req.body?.full_name !== undefined ? normFullName(req.body.full_name) : (t.full_name || '');
  if (!ROLES.includes(role) || typeof active !== 'boolean') return res.status(400).json({ error: 'Dữ liệu không hợp lệ' });
  if (email && !emailOk(email)) return res.status(400).json({ error: 'Email không hợp lệ' });
  if (email && (await pool.query('SELECT 1 FROM users WHERE lower(email)=$1 AND id<>$2', [email, id])).rowCount)
    return res.status(409).json({ error: 'Email đã được dùng cho tài khoản khác' });
  if (password !== undefined && password !== '' && !passOk(password)) return res.status(400).json({ error: 'Mật khẩu phải từ 8 đến 128 ký tự' });
  if (devs !== undefined && !Array.isArray(devs)) return res.status(400).json({ error: 'Danh sách thiết bị không hợp lệ' });
  if (sts !== undefined && !Array.isArray(sts)) return res.status(400).json({ error: 'Danh sách site không hợp lệ' });
  const losesAdmin = t.role === 'admin' && t.active && (role !== 'admin' || !active);
  if (losesAdmin) {
    if (id === req.user.id) return res.status(400).json({ error: 'Không thể tự hạ quyền hoặc khóa chính mình' });
    if (!(await otherActiveAdmins(id))) return res.status(400).json({ error: 'Phải còn ít nhất một quản trị viên hoạt động' });
  }
  const client = await pool.connect();
  try {
    await client.query('BEGIN');
    await client.query('UPDATE users SET role=$2, active=$3, email=$4, full_name=$5 WHERE id=$1', [id, role, active, email || null, fullName || null]);
    if (password) await client.query('UPDATE users SET password_hash=$2, token_version=token_version+1 WHERE id=$1',
      [id, await bcrypt.hash(password, 10)]);
    if (devs !== undefined) await setUserDevices(client, id, role === 'admin' ? [] : devs);
    if (sts !== undefined) await setUserSites(client, id, role === 'admin' ? [] : sts);
    await client.query('COMMIT');
  } catch (e) { await client.query('ROLLBACK'); throw e; } finally { client.release(); }
  kickUser(id);
  audit(req.user.username, 'user_update', `${t.username}: role=${role} active=${active}${email !== (t.email || '') ? ' email=' + (email || '(bỏ)') : ''}${password ? ' +đổi mật khẩu' : ''}${devs ? ' +gán thiết bị' : ''}${sts ? ' +gán site' : ''}`, req.ip);
  res.json({ ok: true });
}));

app.delete('/api/admin/users/:id', admin, wrap(async (req, res) => {
  const id = parseInt(req.params.id);
  if (id === req.user.id) return res.status(400).json({ error: 'Không thể tự xóa chính mình' });
  const t = (await pool.query('SELECT * FROM users WHERE id=$1', [id])).rows[0];
  if (!t) return res.status(404).json({ error: 'Không tìm thấy người dùng' });
  if (t.role === 'admin' && t.active && !(await otherActiveAdmins(id)))
    return res.status(400).json({ error: 'Phải còn ít nhất một quản trị viên hoạt động' });
  kickUser(id);
  await pool.query('DELETE FROM users WHERE id=$1', [id]);
  audit(req.user.username, 'user_delete', t.username, req.ip);
  res.json({ ok: true });
}));

app.patch('/api/admin/devices/:id', admin, wrap(async (req, res) => {
  const b = req.body || {};
  const ex = (await pool.query('SELECT * FROM devices WHERE id=$1', [req.params.id])).rows[0];
  if (!ex) return res.status(404).json({ error: 'Không tìm thấy thiết bị' });
  if (b.name !== undefined) {
    const name = String(b.name || '').trim().slice(0, 64);
    await pool.query('UPDATE devices SET name=$2 WHERE id=$1', [req.params.id, name || null]);
    audit(req.user.username, 'device_rename', `${req.params.id} -> ${name}`, req.ip);
  }
  if (b.room_id !== undefined) {   // gán thiết bị (bộ trung tâm phòng tắm) vào phòng; null = bỏ gán
    const room = b.room_id === null ? null : parseInt(b.room_id);
    if (room !== null && !(await pool.query('SELECT 1 FROM rooms WHERE id=$1', [room])).rowCount)
      return res.status(400).json({ error: 'Phòng tắm không tồn tại' });
    await pool.query('UPDATE devices SET room_id=$2 WHERE id=$1', [req.params.id, room]);
    audit(req.user.username, 'device_room', `${req.params.id} -> phòng ${room ?? '(bỏ gán)'}`, req.ip);
    refreshUiPerms();
  }
  res.json({ ok: true });
}));

app.delete('/api/admin/devices/:id', admin, wrap(async (req, res) => {
  const ws = devices.get(req.params.id); if (ws) ws.terminate();
  await pool.query('DELETE FROM commands WHERE device_id=$1', [req.params.id]);
  await pool.query('DELETE FROM devices WHERE id=$1', [req.params.id]);
  audit(req.user.username, 'device_delete', req.params.id, req.ip);
  res.json({ ok: true });
}));

// Cấp token thiết bị cho trang "Nạp firmware" (chỉ admin) để ghi vào phân vùng cấu hình của ESP32
app.get('/api/admin/provision', admin, (req, res) => {
  res.set('Cache-Control', 'no-store');
  res.json({ token: DEVICE_TOKEN });
});

app.post('/api/admin/flash-log', admin, wrap(async (req, res) => {
  const { firmware = '', device_id = '', chip = '' } = req.body || {};
  audit(req.user.username, 'firmware_flash', `${String(firmware).slice(0, 64)} -> ${String(device_id).slice(0, 64)} (${String(chip).slice(0, 32)})`, req.ip);
  res.json({ ok: true });
}));

app.get('/api/admin/audit', admin, wrap(async (req, res) => {
  const limit = Math.min(parseInt(req.query.limit) || 200, 1000);
  res.json((await pool.query('SELECT * FROM audit_log ORDER BY id DESC LIMIT $1', [limit])).rows);
}));

// ---------- Site → khu → phòng tắm ----------
// Một site (trại, cơ sở) có nhiều phòng tắm; mỗi phòng thuộc một khu (vd "Khu nái", "Khu cách ly").
// Mỗi phòng tắm có một bộ trung tâm (thiết bị Hub) gửi dữ liệu các ô tắm của phòng đó.
const txt = (v, max) => String(v ?? '').trim().slice(0, max);

app.get('/api/sites', auth(), wrap(async (req, res) => {
  const u = req.user;
  const siteF = u.sites === null ? null : [...u.sites];
  const devF = u.devices === null ? null : [...u.devices];
  const sites = (await pool.query('SELECT * FROM sites WHERE ($1::int[] IS NULL OR id = ANY($1)) ORDER BY name', [siteF])).rows;
  const rooms = (await pool.query('SELECT * FROM rooms WHERE site_id = ANY($1) ORDER BY area, name', [sites.map(s => s.id)])).rows;
  // Thiết bị trong phòng + số liệu hôm nay (lượt, đạt, vi phạm)
  const devs = (await pool.query(`
    SELECT d.id, d.name, d.room_id, d.last_seen,
      (SELECT data FROM telemetry t WHERE t.device_id = d.id ORDER BY ts DESC LIMIT 1) AS last_data,
      (SELECT json_build_object('sessions', count(*), 'passed', count(*) FILTER (WHERE result='dat'), 'fails', COALESCE(sum(fails),0))
         FROM shower_sessions s WHERE s.device_id = d.id AND s.ended_at >= current_date) AS today
    FROM devices d WHERE d.room_id = ANY($1) AND ($2::text[] IS NULL OR d.id = ANY($2)) ORDER BY d.id`,
    [rooms.map(r => r.id), devF])).rows.map(d => ({ ...d, online: devices.has(d.id) }));
  for (const r of rooms) r.devices = devs.filter(d => d.room_id === r.id);
  for (const s of sites) s.rooms = rooms.filter(r => r.site_id === s.id);
  res.json(sites);
}));

app.post('/api/admin/sites', admin, wrap(async (req, res) => {
  const name = txt(req.body?.name, 80);
  if (!name) return res.status(400).json({ error: 'Chưa nhập tên site' });
  const r = await pool.query('INSERT INTO sites(name, address, note) VALUES($1,$2,$3) RETURNING *',
    [name, txt(req.body.address, 200) || null, txt(req.body.note, 200) || null]);
  audit(req.user.username, 'site_create', name, req.ip);
  res.json(r.rows[0]);
}));
app.patch('/api/admin/sites/:id', admin, wrap(async (req, res) => {
  const name = txt(req.body?.name, 80);
  if (!name) return res.status(400).json({ error: 'Chưa nhập tên site' });
  const r = await pool.query('UPDATE sites SET name=$2, address=$3, note=$4 WHERE id=$1 RETURNING *',
    [parseInt(req.params.id), name, txt(req.body.address, 200) || null, txt(req.body.note, 200) || null]);
  if (!r.rowCount) return res.status(404).json({ error: 'Không tìm thấy site' });
  audit(req.user.username, 'site_update', name, req.ip);
  res.json(r.rows[0]);
}));
app.delete('/api/admin/sites/:id', admin, wrap(async (req, res) => {
  // Xóa site: xóa các phòng của site, thiết bị trong phòng trở thành "chưa gán" (không mất dữ liệu)
  const r = await pool.query('DELETE FROM sites WHERE id=$1 RETURNING name', [parseInt(req.params.id)]);
  if (!r.rowCount) return res.status(404).json({ error: 'Không tìm thấy site' });
  audit(req.user.username, 'site_delete', r.rows[0].name, req.ip);
  refreshUiPerms();
  res.json({ ok: true });
}));

const roomBody = (b) => ({ area: txt(b.area, 80) || 'Chung', name: txt(b.name, 80), note: txt(b.note, 200) || null });
app.post('/api/admin/rooms', admin, wrap(async (req, res) => {
  const b = roomBody(req.body || {}), site = parseInt(req.body?.site_id);
  if (!b.name) return res.status(400).json({ error: 'Chưa nhập tên phòng tắm' });
  if (!(await pool.query('SELECT 1 FROM sites WHERE id=$1', [site])).rowCount) return res.status(400).json({ error: 'Site không tồn tại' });
  const r = await pool.query('INSERT INTO rooms(site_id, area, name, note) VALUES($1,$2,$3,$4) RETURNING *', [site, b.area, b.name, b.note]);
  audit(req.user.username, 'room_create', `${b.area} / ${b.name} (site ${site})`, req.ip);
  res.json(r.rows[0]);
}));
app.patch('/api/admin/rooms/:id', admin, wrap(async (req, res) => {
  const b = roomBody(req.body || {});
  if (!b.name) return res.status(400).json({ error: 'Chưa nhập tên phòng tắm' });
  const r = await pool.query('UPDATE rooms SET area=$2, name=$3, note=$4 WHERE id=$1 RETURNING *', [parseInt(req.params.id), b.area, b.name, b.note]);
  if (!r.rowCount) return res.status(404).json({ error: 'Không tìm thấy phòng tắm' });
  audit(req.user.username, 'room_update', `${b.area} / ${b.name}`, req.ip);
  res.json(r.rows[0]);
}));
app.delete('/api/admin/rooms/:id', admin, wrap(async (req, res) => {
  const r = await pool.query('DELETE FROM rooms WHERE id=$1 RETURNING area, name', [parseInt(req.params.id)]);
  if (!r.rowCount) return res.status(404).json({ error: 'Không tìm thấy phòng tắm' });
  audit(req.user.username, 'room_delete', `${r.rows[0].area} / ${r.rows[0].name}`, req.ip);
  refreshUiPerms();
  res.json({ ok: true });
}));

// ---------- Thông báo (lưu DB + realtime + Web Push tới app PWA) ----------
let vapid = null;   // { publicKey, privateKey }
async function initPush() {
  let pub = process.env.VAPID_PUBLIC_KEY, priv = process.env.VAPID_PRIVATE_KEY;
  if (!pub || !priv) {   // tự sinh một lần, lưu DB để khóa không đổi khi restart
    const r = await pool.query("SELECT value FROM settings WHERE key='vapid'");
    if (r.rowCount) ({ publicKey: pub, privateKey: priv } = r.rows[0].value);
    else {
      ({ publicKey: pub, privateKey: priv } = webpush.generateVAPIDKeys());
      await pool.query("INSERT INTO settings(key, value) VALUES('vapid', $1)", [{ publicKey: pub, privateKey: priv }]);
    }
  }
  webpush.setVapidDetails(process.env.VAPID_SUBJECT || 'mailto:admin@example.com', pub, priv);
  vapid = { publicKey: pub, privateKey: priv };
}

async function devicePlace(devId) {
  const r = await pool.query(`
    SELECT d.name AS device_name, r.id AS room_id, r.name AS room_name, r.area, s.id AS site_id, s.name AS site_name
    FROM devices d LEFT JOIN rooms r ON r.id = d.room_id LEFT JOIN sites s ON s.id = r.site_id WHERE d.id=$1`, [devId]);
  const p = r.rows[0] || {};
  p.label = p.room_name ? `${p.site_name} · ${p.area} · ${p.room_name}` : (p.device_name || devId);
  return p;
}

async function notify(devId, kind, title, body, data = {}) {
  const pl = await devicePlace(devId);
  const n = (await pool.query(`INSERT INTO notifications(device_id, site_id, room_id, kind, title, body, data)
    VALUES($1,$2,$3,$4,$5,$6,$7) RETURNING *`, [devId, pl.site_id || null, pl.room_id || null, kind, title, body, data])).rows[0];
  n.place = pl.label;
  broadcast({ type: 'notification', ...n }, devId);
  // Người nhận: tài khoản đang hoạt động, bật loại thông báo này, có quyền xem thiết bị (admin / gán thiết bị / gán site)
  const subs = await pool.query(`
    SELECT ps.id, ps.endpoint, ps.p256dh, ps.auth FROM push_subs ps JOIN users u ON u.id = ps.user_id
    WHERE u.active AND $2 = ANY(u.notify_kinds) AND (u.role = 'admin'
      OR EXISTS (SELECT 1 FROM user_devices ud WHERE ud.user_id = u.id AND ud.device_id = $1)
      OR EXISTS (SELECT 1 FROM user_sites us JOIN rooms r ON r.site_id = us.site_id JOIN devices d ON d.room_id = r.id
                 WHERE us.user_id = u.id AND d.id = $1))`, [devId, kind]);
  const payload = JSON.stringify({ id: n.id, kind, title, body: `${pl.label}\n${body}`, url: '/app.html#thong-bao' });
  await Promise.all(subs.rows.map(sub => sendPush(sub, payload)));
  return n;
}

async function sendPush(sub, payload) {
  if (!vapid) return;
  try {
    await webpush.sendNotification({ endpoint: sub.endpoint, keys: { p256dh: sub.p256dh, auth: sub.auth } }, payload,
      { TTL: 3600, urgency: 'high' });
  } catch (e) {
    if (e.statusCode === 404 || e.statusCode === 410) await pool.query('DELETE FROM push_subs WHERE id=$1', [sub.id]);  // máy đã hủy đăng ký
    else console.error('[push]', e.statusCode || '', e.body || e.message);
  }
}

app.get('/api/notifications', auth(), wrap(async (req, res) => {
  const u = req.user, v = [], w = [];
  if (u.devices !== null) { v.push([...u.devices]); w.push(`n.device_id = ANY($${v.length})`); }
  if (req.query.site) { v.push(parseInt(req.query.site)); w.push(`n.site_id = $${v.length}`); }
  if (NOTIFY_KINDS.includes(req.query.kind)) { v.push(req.query.kind); w.push(`n.kind = $${v.length}`); }
  if (parseInt(req.query.before)) { v.push(parseInt(req.query.before)); w.push(`n.id < $${v.length}`); }
  v.push(Math.min(parseInt(req.query.limit) || 50, 200));
  const r = await pool.query(`
    SELECT n.*, CASE WHEN r.id IS NULL THEN COALESCE(d.name, n.device_id) ELSE s.name || ' · ' || r.area || ' · ' || r.name END AS place
    FROM notifications n LEFT JOIN rooms r ON r.id = n.room_id LEFT JOIN sites s ON s.id = n.site_id LEFT JOIN devices d ON d.id = n.device_id
    ${w.length ? 'WHERE ' + w.join(' AND ') : ''} ORDER BY n.id DESC LIMIT $${v.length}`, v);
  res.json(r.rows);
}));

app.get('/api/push/key', auth(), (req, res) => res.json({ publicKey: vapid && vapid.publicKey }));

app.post('/api/push/subscribe', auth(), wrap(async (req, res) => {
  const s = req.body?.subscription || {};
  const endpoint = String(s.endpoint || ''), p256dh = String(s.keys?.p256dh || ''), a = String(s.keys?.auth || '');
  if (!/^https:\/\//.test(endpoint) || endpoint.length > 1000 || !p256dh || !a || p256dh.length > 200 || a.length > 100)
    return res.status(400).json({ error: 'Đăng ký thông báo không hợp lệ' });
  await pool.query(`INSERT INTO push_subs(user_id, endpoint, p256dh, auth, ua) VALUES($1,$2,$3,$4,$5)
    ON CONFLICT (endpoint) DO UPDATE SET user_id=$1, p256dh=$3, auth=$4, ua=$5`,
    [req.user.id, endpoint, p256dh, a, txt(req.headers['user-agent'], 200)]);
  audit(req.user.username, 'push_subscribe', txt(req.headers['user-agent'], 80), req.ip);
  res.json({ ok: true });
}));

app.post('/api/push/unsubscribe', auth(), wrap(async (req, res) => {
  await pool.query('DELETE FROM push_subs WHERE endpoint=$1 AND user_id=$2', [String(req.body?.endpoint || ''), req.user.id]);
  res.json({ ok: true });
}));

app.post('/api/push/test', auth(), wrap(async (req, res) => {
  const subs = await pool.query('SELECT * FROM push_subs WHERE user_id=$1', [req.user.id]);
  const payload = JSON.stringify({ kind: 'test', title: 'Thông báo thử', body: 'App Hub Tắm đã nhận được thông báo.', url: '/app.html#thong-bao' });
  await Promise.all(subs.rows.map(s => sendPush(s, payload)));
  res.json({ ok: true, devices: subs.rowCount });
}));

app.put('/api/me/notify', auth(), wrap(async (req, res) => {
  const kinds = Array.isArray(req.body?.kinds) ? [...new Set(req.body.kinds.filter(k => NOTIFY_KINDS.includes(k)))] : null;
  if (!kinds) return res.status(400).json({ error: 'Danh sách loại thông báo không hợp lệ' });
  await pool.query('UPDATE users SET notify_kinds=$2 WHERE id=$1', [req.user.id, kinds]);
  res.json({ ok: true, kinds });
}));

// ---------- Demo tắm: người dùng thẻ RFID + lượt tắm ----------
const UID_RE = /^[0-9A-F]{4,20}$/;
const RESULTS = ['dat', 'khong_dat', 'chua_dat'];
const recentTaps = [];   // thẻ vừa quẹt (giữ trong RAM, 50 lần gần nhất) để đăng ký thẻ mới
const num = (v, lo, hi) => typeof v === 'number' && Number.isFinite(v) && v >= lo && v <= hi;
const r1 = (v) => Math.round((v || 0) * 10) / 10;

async function personByUid(uid) {
  if (!uid) return null;
  return (await pool.query('SELECT id, name FROM shower_people WHERE card_uid=$1', [uid])).rows[0] || null;
}

async function handleDeviceEvent(ws, devId, m) {
  const uid = typeof m.uid === 'string' ? m.uid.toUpperCase() : '';
  if (uid && !UID_RE.test(uid)) return;
  if (m.kind === 'card') {
    if (!uid || !Number.isInteger(m.stall)) return;
    const p = await personByUid(uid);
    const tap = { device_id: devId, stall: m.stall, uid, name: p ? p.name : null, ts: new Date().toISOString() };
    recentTaps.unshift(tap); recentTaps.length = Math.min(recentTaps.length, 50);
    broadcast({ type: 'card_tap', ...tap }, devId);
  } else if (m.kind === 'shower_session') {
    const sid = String(m.sid || '').slice(0, 40);
    if (!sid || !int(m.stall, 1, 32) || !RESULTS.includes(m.result)) return;
    const ago = num(m.ended_ago_s, 0, 30 * 86400) ? m.ended_ago_s : 0;
    const dur = num(m.duration_s, 0, 86400) ? m.duration_s : 0;
    const p = await personByUid(uid);
    const liters = num(m.water_l, 0, 1e6);   // bộ trung tâm S3: nước tính bằng lít (YF-S201)
    const r = await pool.query(`
      INSERT INTO shower_sessions(device_id, sid, stall, card_uid, person_name, result, water_s, target_s, fails, ended_at, started_at, water_l, target_l, soap, grp)
      VALUES($1,$2,$3,$4,$5,$6,$7,$8,$9, now() - make_interval(secs => $10::float8), now() - make_interval(secs => $10::float8 + $11::float8), $12,$13,$14,$15)
      ON CONFLICT (device_id, sid) DO NOTHING RETURNING *`,
      [devId, sid, m.stall, uid || null, p ? p.name : null, m.result,
       liters ? null : num(m.water_s, 0, 1e6) ? m.water_s : 0, liters ? null : num(m.target_s, 0, 1e6) ? m.target_s : 0,
       int(m.fails, 0, 10000) ? m.fails : 0, ago, dur,
       liters ? m.water_l : null, liters && num(m.target_l, 0, 1e6) ? m.target_l : null,
       SOAP_STATES.includes(m.soap) ? m.soap : null, int(m.group, 1, 2) ? m.group : null]);
    ws.send(JSON.stringify({ type: 'event_ack', sid }));   // kể cả khi trùng: thiết bị bỏ khỏi hàng đợi
    if (r.rowCount) {
      const row = r.rows[0];
      broadcast({ type: 'shower_session', ...row }, devId);
      const who = row.person_name || (uid ? 'Thẻ ' + uid : '');
      await notify(devId, 'session', `Ô ${row.stall}: hoàn thành lượt tắm – ${RESULT_VI[row.result]}`,
        `${who ? who + ' · ' : ''}nước ${waterTxt(row)}${row.fails ? ` · ${row.fails} lần vi phạm` : ''}${row.soap ? ` · xà phòng: ${SOAP_VI[row.soap]}` : ''}`,
        { stall: row.stall, result: row.result, uid: uid || null, session_id: row.id });
    }
  } else if (m.kind === 'stall_fail') {
    // Ô tắm vừa chuyển sang KHÔNG ĐẠT (xả nước khi không có người)
    if (!int(m.stall, 1, 64)) return;
    if (m.eid !== undefined && !(await firstSeen(ws, devId, m.eid))) return;
    const p = await personByUid(uid);
    const who = p ? p.name : uid ? 'Thẻ ' + uid : '';
    await notify(devId, 'stall_fail', `Ô ${m.stall}: tắm KHÔNG ĐẠT`,
      `${who ? who + ' · ' : ''}Xả nước khi không có người${num(m.nopres_s, 0, 3600) ? ` (${r1(m.nopres_s)} s)` : ''}, yêu cầu tắm lại`,
      { stall: m.stall, uid: uid || null });
    spk.onEvent(devId, 'stall_fail', { o: m.stall });
  } else if (m.kind === 'door') {
    // Quẹt thẻ ở cửa vào khu sạch: được mở (có lượt đạt) hoặc bị từ chối
    const eid = String(m.eid || '').slice(0, 40);
    if (!eid || typeof m.allowed !== 'boolean') return;
    const door = DOOR_VI[m.door] ? m.door : 'sach';
    const p = await personByUid(uid);
    const r = await pool.query(`
      INSERT INTO door_events(device_id, eid, door, card_uid, person_name, allowed, reason, ts)
      VALUES($1,$2,$3,$4,$5,$6,$7, now() - make_interval(secs => $8::float8))
      ON CONFLICT (device_id, eid) DO NOTHING RETURNING *`,
      [devId, eid, door, uid || null, p ? p.name : null, m.allowed, txt(m.reason, 120) || null,
       num(m.ago_s, 0, 30 * 86400) ? m.ago_s : 0]);
    ws.send(JSON.stringify({ type: 'event_ack', eid }));
    if (r.rowCount) {
      const who = p ? p.name : uid ? 'Thẻ ' + uid : 'Không rõ thẻ';
      broadcast({ type: 'door_event', ...r.rows[0] }, devId);
      await notify(devId, 'door', (m.allowed ? `Vào ${DOOR_VI[door]}: ${who}` : `Từ chối vào ${DOOR_VI[door]}: ${who}`),
        m.allowed ? 'Đã có lượt tắm đạt, cửa đã mở' : (txt(m.reason, 120) || 'Chưa có lượt tắm đạt'),
        { allowed: m.allowed, uid: uid || null, door });
      if (!m.allowed) spk.onEvent(devId, 'door_deny', { cua: DOOR_VI[door] });
    }
  } else if (m.kind === 'group_cycle') {
    // Bộ trung tâm S3 (bản không thẻ): kết thúc một chu kỳ nhóm ở cửa qua khu sạch
    const eid = String(m.eid || '').slice(0, 40);
    if (!eid || !int(m.door, 1, 2) || !int(m.in, 0, 10000)) return;
    const n = (v) => int(v, 0, 1e6) ? v : 0;
    const ago = num(m.ago_s, 0, 30 * 86400) ? m.ago_s : 0;
    const dur = n(m.duration_s);
    const stallsOk = typeof m.stalls_fail === 'string' && /^[0-9,]{1,90}$/.test(m.stalls_fail);
    const r = await pool.query(`
      INSERT INTO group_cycles(device_id, eid, door, n_in, n_out, passes, fails, late, no_c1, forced, released, wait_s, duration_s, stalls_fail, end_reason, ended_at, started_at, early)
      VALUES($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12,$13,$14,$15, now() - make_interval(secs => $16::float8), now() - make_interval(secs => $16::float8 + $17::float8), $18)
      ON CONFLICT (device_id, eid) DO NOTHING RETURNING *`,
      [devId, eid, m.door, m.in, n(m.out), n(m.passes), n(m.fails), n(m.late), n(m.no_c1), m.forced === true, m.released !== false,
       n(m.wait_s), dur, stallsOk ? m.stalls_fail : null, txt(m.end, 20) || null, ago, dur, n(m.early)]);
    ws.send(JSON.stringify({ type: 'event_ack', eid }));
    if (r.rowCount) {
      const row = r.rows[0];
      broadcast({ type: 'group_cycle', ...row }, devId);
      const short = row.released && grpShortOut(row);
      if (row.forced || short || !row.released)
        await notify(devId, 'door', row.forced ? `Cửa ${row.door}: nhóm được CHO QUA CƯỠNG BỨC` : !row.released ? `Cửa ${row.door}: chu kỳ nhóm bị hủy` : `Cửa ${row.door}: số người qua khu sạch ít hơn số người vào`,
          `Vào ${row.n_in}, qua ${row.n_out}, đạt ${row.passes}${row.fails ? `, ${row.fails} lần không đạt` : ''}${row.early ? `, ${row.early} lần qua sớm` : ''}${row.stalls_fail ? ` · ô còn lỗi: ${row.stalls_fail}` : ''}`,
          { door: row.door, cycle_id: row.id, forced: row.forced });
    }
  } else if (['soap', 'soap_skip', 'soap_low', 'door_alarm', 'node_link', 'group_alarm', 'group_early', 'sensor_fault'].includes(m.kind)) {
    // Sự kiện của bộ trung tâm S3 (demo 07): luôn có eid, gửi lại tới khi nhận event_ack
    if (!(await firstSeen(ws, devId, m.eid))) return;
    const ago = num(m.ago_s, 0, 30 * 86400) ? m.ago_s : 0;
    if (m.kind === 'soap') {   // phun xà phòng ở trạm (không báo app, chỉ lưu)
      if (!uid || !int(m.station, 1, 64)) return;
      const p = await personByUid(uid);
      const r = await pool.query(`INSERT INTO soap_events(device_id, eid, station, card_uid, person_name, ok, sprayed_s, ts)
        VALUES($1,$2,$3,$4,$5,$6,$7, now() - make_interval(secs => $8::float8)) ON CONFLICT DO NOTHING RETURNING *`,
        [devId, String(m.eid).slice(0, 40), m.station, uid, p ? p.name : null, m.ok === true, num(m.sprayed_s, 0, 600) ? m.sprayed_s : 0, ago]);
      if (r.rowCount) broadcast({ type: 'soap_event', ...r.rows[0] }, devId);
    } else if (m.kind === 'soap_skip') {
      if (!int(m.stall, 1, 64)) return;
      const p = await personByUid(uid);
      await notify(devId, 'soap', `Ô ${m.stall}: chưa phun xà phòng`,
        `${p ? p.name : uid ? 'Thẻ ' + uid : 'Không rõ thẻ'} quẹt thẻ vào ô khi chưa qua trạm xà phòng, đã yêu cầu quay lại`,
        { stall: m.stall, uid: uid || null });
      spk.onEvent(devId, 'soap_skip', { o: m.stall });
    } else if (m.kind === 'soap_low') {
      if (!int(m.station, 1, 64) || typeof m.low !== 'boolean') return;
      await notify(devId, 'soap', m.low ? `Lối vào ${m.station}: bình sát trùng sắp hết` : `Lối vào ${m.station}: đã châm đầy`,
        m.low ? 'Cần châm thêm dung dịch. Trong lúc chờ, bơm phun không chạy nhưng vẫn đếm người vào.' : 'Bơm phun hoạt động bình thường trở lại.',
        { station: m.station, low: m.low });
      if (m.low) spk.onEvent(devId, 'soap_low', { tram: m.station });
    } else if (m.kind === 'door_alarm') {
      const door = DOOR_VI[m.door] ? m.door : 'sach';
      await notify(devId, 'door', `Cửa ${DOOR_VI[door]} mở quá lâu`,
        `Cửa đang mở${num(m.open_s, 0, 86400) ? ` ${Math.round(m.open_s)} giây` : ''}, hãy kiểm tra và đóng cửa`, { door, alarm: true });
      spk.onEvent(devId, 'door_alarm', { cua: DOOR_VI[door] });
    } else if (m.kind === 'group_alarm') {
      if (!int(m.door, 1, 2) || !GRP_BLOCK_VI[m.reason]) return;
      const stalls = typeof m.stalls === 'string' && /^[0-9,]{1,90}$/.test(m.stalls) ? m.stalls : '';
      const why = m.reason === 'o_loi' ? `ô ${stalls} chưa đạt, phải tắm lại` : `mới ${int(m.passes, 0, 1e4) ? m.passes : 0}/${int(m.in, 0, 1e4) ? m.in : 0} lượt đạt`;
      await notify(devId, 'door', `Cửa ${m.door}: hết giờ nhưng chưa được qua khu sạch`, `${GRP_BLOCK_VI[m.reason]}: ${why}. Loa nhắc tới khi đạt (hoặc người quản lý cho qua cưỡng bức).`,
        { door: m.door, reason: m.reason, stalls });
      spk.onEvent(devId, 'group_hold', { lydo: m.reason === 'o_loi' ? `ô tắm số ${stalls.split(',').join(', ')} chưa đạt` : 'số lượt tắm đạt chưa đủ', cua: `cửa ${m.door}` });
    } else if (m.kind === 'group_early') {
      // có người qua cửa khu sạch khi nhóm chưa được mời (cửa không khóa, chỉ có loa)
      if (!int(m.door, 1, 2)) return;
      const stalls = typeof m.stalls === 'string' && /^[0-9,]{1,90}$/.test(m.stalls) ? m.stalls : '';
      const why = GRP_BLOCK_VI[m.reason] || (m.reason === 'cho_het_gio' ? 'Chưa hết giờ tắm' : m.reason === 'o_dang_tam' ? 'Còn ô đang tắm' : 'Chưa được mời');
      await notify(devId, 'door', `Cửa ${m.door}: có người qua khu sạch khi chưa được phép`,
        `${why}${stalls ? ` (ô ${stalls})` : ''}. Vào ${int(m.in, 0, 1e4) ? m.in : 0}, đạt ${int(m.passes, 0, 1e4) ? m.passes : 0}.`,
        { door: m.door, early: true, reason: txt(m.reason, 20) || null, stalls });
      spk.onEvent(devId, 'group_early', { cua: `cửa ${m.door}` });
    } else if (m.kind === 'sensor_fault') {
      // ô tắm báo lỗi cảm biến (đèn đỏ ở ô chớp mã lỗi tương ứng)
      if (!int(m.stall, 1, 64) || typeof m.on !== 'boolean' || !['flow', 'radar'].includes(m.sensor)) return;
      const name = m.sensor === 'flow' ? 'cảm biến lưu lượng' : 'radar';
      const code = m.sensor === 'flow' ? '4 nhanh 2 chậm' : '2 nhanh 3 chậm';
      await notify(devId, 'device', m.on ? `Ô ${m.stall}: lỗi ${name}` : `Ô ${m.stall}: ${name} hoạt động lại`,
        m.on ? (m.sensor === 'flow'
          ? `Có người trong ô mà không đo được nước (hoặc lưu lượng vô lý). Đèn đỏ ở ô chớp ${code}. Kiểm tra dây và cảm biến YF-S201.`
          : `Radar RD-03 không trả lời. Đèn đỏ ở ô chớp ${code}. Kiểm tra nguồn và dây TX/RX của radar.`)
          : 'Đã hết lỗi.', { stall: m.stall, sensor: m.sensor, on: m.on });
      if (m.on) spk.onEvent(devId, 'sensor_fault', { o: m.stall, cambien: name });
    } else if (m.kind === 'node_link') {
      if (!int(m.node, 1, 64) || typeof m.online !== 'boolean') return;
      const entry = m.role === 'loivao' || m.role === 'xaphong';
      const what = entry ? `Lối vào ${m.node}` : `Ô ${m.node}`;
      await notify(devId, 'device', m.online ? `${what}: đã kết nối lại` : `${what}: mất kết nối với bộ trung tâm`,
        m.online ? 'Bộ trung tâm đã nhận lại tín hiệu.' : 'Không nhận được tín hiệu hơn 1 phút. Kiểm tra nguồn điện của node.',
        { node: m.node, online: m.online });
      if (!m.online) spk.onEvent(devId, 'node_lost', { node: entry ? `Lối vào số ${m.node}` : `Ô tắm số ${m.node}` });
    }
  }
}

// Sự kiện có eid (bộ trung tâm gửi lại khi chưa nhận event_ack): trả ack, trả false nếu đã xử lý rồi
async function firstSeen(ws, devId, eidRaw) {
  const eid = String(eidRaw || '').slice(0, 40);
  if (!eid) return false;
  const r = await pool.query('INSERT INTO device_events_seen(device_id, eid) VALUES($1,$2) ON CONFLICT DO NOTHING', [devId, eid]);
  ws.send(JSON.stringify({ type: 'event_ack', eid }));
  return r.rowCount > 0;
}
const SOAP_STATES = ['ok', 'none', 'waived', 'unknown'];
const GRP_BLOCK_VI = { o_loi: 'Còn ô tắm lỗi', thieu_luot: 'Thiếu lượt tắm đạt' };
const grpShortOut = (r) => r.end_reason !== 'nhom_moi' && r.n_out < r.n_in;

// Lịch sử chu kỳ nhóm (bản không thẻ)
app.get('/api/shower/cycles', auth(), wrap(async (req, res) => {
  const u = req.user, v = [], w = [];
  if (u.devices !== null) { v.push([...u.devices]); w.push(`c.device_id = ANY($${v.length})`); }
  if (req.query.device) { v.push(String(req.query.device)); w.push(`c.device_id = $${v.length}`); }
  v.push(Math.min(parseInt(req.query.limit) || 30, 500));
  const r = await pool.query(`SELECT c.*, d.name AS device_name FROM group_cycles c LEFT JOIN devices d ON d.id = c.device_id
    ${w.length ? 'WHERE ' + w.join(' AND ') : ''} ORDER BY c.ended_at DESC LIMIT $${v.length}`, v);
  res.json(r.rows);
}));
const SOAP_VI = { ok: 'đã phun', none: 'chưa phun', waived: 'được miễn', unknown: 'không rõ (mất liên lạc)' };
const DOOR_VI = { sach: 'khu sạch', sach2: 'khu sạch (cửa 2)', vao: 'cửa vào' };
const waterTxt = (r) => r.water_l != null ? `${r1(r.water_l)}/${r1(r.target_l)} L` : `${r1(r.water_s)}/${r1(r.target_s)}`;

app.get('/api/shower/soaps', auth(), wrap(async (req, res) => {
  const u = req.user, v = [], w = [];
  if (u.devices !== null) { v.push([...u.devices]); w.push(`e.device_id = ANY($${v.length})`); }
  if (parseInt(req.query.site)) { v.push(parseInt(req.query.site)); w.push(`r.site_id = $${v.length}`); }
  if (/^\d{4}-\d{2}-\d{2}$/.test(req.query.from || '')) { v.push(req.query.from); w.push(`e.ts >= $${v.length}::date`); }
  if (/^\d{4}-\d{2}-\d{2}$/.test(req.query.to || '')) { v.push(req.query.to); w.push(`e.ts < $${v.length}::date + interval '1 day'`); }
  v.push(Math.min(parseInt(req.query.limit) || 100, 1000));
  const r = await pool.query(`
    SELECT e.*, COALESCE(e.person_name, p.name) AS person_name,
      CASE WHEN r.id IS NULL THEN COALESCE(d.name, e.device_id) ELSE s.name || ' · ' || r.area || ' · ' || r.name END AS place
    FROM soap_events e LEFT JOIN shower_people p ON p.card_uid = e.card_uid LEFT JOIN devices d ON d.id = e.device_id
      LEFT JOIN rooms r ON r.id = d.room_id LEFT JOIN sites s ON s.id = r.site_id
    ${w.length ? 'WHERE ' + w.join(' AND ') : ''} ORDER BY e.ts DESC LIMIT $${v.length}`, v);
  res.json(r.rows);
}));

app.get('/api/shower/doors', auth(), wrap(async (req, res) => {
  const u = req.user, v = [], w = [];
  if (u.devices !== null) { v.push([...u.devices]); w.push(`e.device_id = ANY($${v.length})`); }
  if (parseInt(req.query.site)) { v.push(parseInt(req.query.site)); w.push(`r.site_id = $${v.length}`); }
  if (/^\d{4}-\d{2}-\d{2}$/.test(req.query.from || '')) { v.push(req.query.from); w.push(`e.ts >= $${v.length}::date`); }
  if (/^\d{4}-\d{2}-\d{2}$/.test(req.query.to || '')) { v.push(req.query.to); w.push(`e.ts < $${v.length}::date + interval '1 day'`); }
  v.push(Math.min(parseInt(req.query.limit) || 100, 1000));
  const r = await pool.query(`
    SELECT e.*, COALESCE(e.person_name, p.name) AS person_name,
      CASE WHEN r.id IS NULL THEN COALESCE(d.name, e.device_id) ELSE s.name || ' · ' || r.area || ' · ' || r.name END AS place
    FROM door_events e LEFT JOIN shower_people p ON p.card_uid = e.card_uid LEFT JOIN devices d ON d.id = e.device_id
      LEFT JOIN rooms r ON r.id = d.room_id LEFT JOIN sites s ON s.id = r.site_id
    ${w.length ? 'WHERE ' + w.join(' AND ') : ''} ORDER BY e.ts DESC LIMIT $${v.length}`, v);
  res.json(r.rows);
}));

async function listSessions(req, limit) {
  const q = req.query, w = [], v = [];
  const add = (cond, ...vals) => { let c = cond; for (const val of vals) { v.push(val); c = c.replace('?', '$' + v.length); } w.push(c); };
  if (req.user.devices !== null) add('s.device_id = ANY(?)', [...req.user.devices]);
  if (q.device) add('s.device_id = ?', String(q.device));
  if (parseInt(q.site)) add('r.site_id = ?', parseInt(q.site));
  if (/^\d{4}-\d{2}-\d{2}$/.test(q.from || '')) add('s.ended_at >= ?::date', q.from);
  if (/^\d{4}-\d{2}-\d{2}$/.test(q.to || '')) add("s.ended_at < ?::date + interval '1 day'", q.to);
  if (RESULTS.includes(q.result)) add('s.result = ?', q.result);
  if (q.q) { const t = '%' + String(q.q).slice(0, 64) + '%'; add("(COALESCE(p.name, s.person_name, '') ILIKE ? OR COALESCE(s.card_uid, '') ILIKE ?)", t, t); }
  v.push(limit);
  const r = await pool.query(`
    SELECT s.id, s.device_id, d.name AS device_name, s.stall, s.card_uid, COALESCE(s.person_name, p.name) AS person_name,
           s.result, s.water_s, s.target_s, s.water_l, s.target_l, s.soap, s.grp, s.fails, s.started_at, s.ended_at,
           CASE WHEN r.id IS NULL THEN COALESCE(d.name, s.device_id) ELSE st.name || ' · ' || r.area || ' · ' || r.name END AS place
    FROM shower_sessions s LEFT JOIN shower_people p ON p.card_uid = s.card_uid LEFT JOIN devices d ON d.id = s.device_id
      LEFT JOIN rooms r ON r.id = d.room_id LEFT JOIN sites st ON st.id = r.site_id
    ${w.length ? 'WHERE ' + w.join(' AND ') : ''} ORDER BY s.ended_at DESC LIMIT $${v.length}`, v);
  return r.rows;
}

app.get('/api/shower/sessions', auth(), wrap(async (req, res) => {
  res.json(await listSessions(req, Math.min(parseInt(req.query.limit) || 200, 2000)));
}));

const RESULT_VI = { dat: 'Đạt', khong_dat: 'Không đạt', chua_dat: 'Chưa đạt (chưa đủ nước)' };
app.get('/api/shower/sessions.csv', auth(), wrap(async (req, res) => {
  const rows = await listSessions(req, 50000);
  const cell = (x) => { const t = x === null || x === undefined ? '' : String(x); return /[",\n;]/.test(t) ? '"' + t.replace(/"/g, '""') + '"' : t; };
  const fmtT = (t) => t ? new Date(t).toLocaleString('vi-VN', { timeZone: process.env.TZ_REPORT || 'Asia/Ho_Chi_Minh' }) : '';
  const lines = [['Thời gian vào', 'Thời gian ra', 'Người tắm', 'Mã thẻ', 'Phòng tắm', 'Ô', 'Kết quả', 'Nước đã tính', 'Mức cần đạt', 'Đơn vị', 'Số lần vi phạm', 'Xà phòng']]
    .concat(rows.map(r => [fmtT(r.started_at), fmtT(r.ended_at), r.person_name || (r.card_uid ? 'Thẻ chưa đăng ký' : 'Không quẹt thẻ'),
      r.card_uid || '', r.place, r.stall, RESULT_VI[r.result] || r.result,
      r.water_l ?? r.water_s, r.target_l ?? r.target_s, r.water_l != null ? 'lít' : 'giây', r.fails, r.soap ? SOAP_VI[r.soap] : '']));
  res.set('Content-Type', 'text/csv; charset=utf-8');
  res.set('Content-Disposition', `attachment; filename="luot-tam-${new Date().toISOString().slice(0, 10)}.csv"`);
  res.send('\ufeff' + lines.map(l => l.map(cell).join(',')).join('\r\n'));   // BOM để Excel đọc đúng tiếng Việt
}));

// Tổng hợp theo người trong khoảng ngày (mặc định hôm nay)
app.get('/api/shower/summary', auth(), wrap(async (req, res) => {
  const day = (x) => /^\d{4}-\d{2}-\d{2}$/.test(x || '') ? x : null;
  const from = day(req.query.from), to = day(req.query.to);
  const v = [from, to], w = ["s.ended_at >= COALESCE($1::date, current_date)", "s.ended_at < COALESCE($2::date, current_date) + interval '1 day'"];
  if (req.user.devices !== null) { v.push([...req.user.devices]); w.push('s.device_id = ANY($3)'); }
  const r = await pool.query(`
    SELECT COALESCE(s.person_name, p.name, CASE WHEN s.card_uid IS NULL THEN 'Không quẹt thẻ' ELSE 'Thẻ ' || s.card_uid END) AS person,
           count(*)::int AS sessions, count(*) FILTER (WHERE s.result = 'dat')::int AS passed,
           sum(s.fails)::int AS fails, max(s.ended_at) AS last_at
    FROM shower_sessions s LEFT JOIN shower_people p ON p.card_uid = s.card_uid
    WHERE ${w.join(' AND ')} GROUP BY 1 ORDER BY 1`, v);
  res.json(r.rows);
}));

app.get('/api/shower/people', auth(), wrap(async (_, res) => {
  res.json((await pool.query('SELECT * FROM shower_people ORDER BY name')).rows);
}));

app.get('/api/shower/taps', admin, (req, res) => res.json(recentTaps));

const personBody = (b) => {
  const card_uid = String(b.card_uid || '').replace(/[^0-9a-f]/gi, '').toUpperCase();
  const name = String(b.name || '').trim().slice(0, 80);
  const note = String(b.note || '').trim().slice(0, 200) || null;
  if (!UID_RE.test(card_uid)) return { error: 'Mã thẻ phải là 4-20 ký tự hex (vd 04A1B2C3)' };
  if (!name) return { error: 'Chưa nhập tên' };
  return { card_uid, name, note, active: b.active !== false };
};

app.post('/api/shower/people', admin, wrap(async (req, res) => {
  const p = personBody(req.body || {});
  if (p.error) return res.status(400).json(p);
  const r = await pool.query('INSERT INTO shower_people(card_uid, name, note, active) VALUES($1,$2,$3,$4) ON CONFLICT (card_uid) DO NOTHING RETURNING *',
    [p.card_uid, p.name, p.note, p.active]);
  if (!r.rowCount) return res.status(409).json({ error: 'Thẻ này đã được gán cho người khác' });
  audit(req.user.username, 'card_add', `${p.card_uid} -> ${p.name}`, req.ip);
  res.json(r.rows[0]);
}));

app.patch('/api/shower/people/:id', admin, wrap(async (req, res) => {
  const p = personBody(req.body || {});
  if (p.error) return res.status(400).json(p);
  try {
    const r = await pool.query('UPDATE shower_people SET card_uid=$2, name=$3, note=$4, active=$5 WHERE id=$1 RETURNING *',
      [parseInt(req.params.id), p.card_uid, p.name, p.note, p.active]);
    if (!r.rowCount) return res.status(404).json({ error: 'Không tìm thấy' });
    audit(req.user.username, 'card_update', `${p.card_uid} -> ${p.name}${p.active ? '' : ' (khóa)'}`, req.ip);
    res.json(r.rows[0]);
  } catch (e) {
    if (e.code === '23505') return res.status(409).json({ error: 'Thẻ này đã được gán cho người khác' });
    throw e;
  }
}));

app.delete('/api/shower/people/:id', admin, wrap(async (req, res) => {
  const r = await pool.query('DELETE FROM shower_people WHERE id=$1 RETURNING card_uid, name', [parseInt(req.params.id)]);
  if (!r.rowCount) return res.status(404).json({ error: 'Không tìm thấy' });
  audit(req.user.username, 'card_delete', `${r.rows[0].card_uid} (${r.rows[0].name})`, req.ip);
  res.json({ ok: true });
}));

// ---------- Loa thông báo văn phòng (demo 08) ----------
const spk = require('./speaker')({ app, pool, auth, wrap, createCommand, devices, audit, broadcast, canSee, devicePlace, DEVICE_TOKEN, safeEq });

app.use((err, req, res, next) => {
  console.error('[error]', err);
  res.status(500).json({ error: 'Lỗi máy chủ' });
});

// ---------- WebSocket ----------
const server = http.createServer(app);
const wssDevice = new WebSocketServer({ noServer: true });
const wssUi = new WebSocketServer({ noServer: true });
const reject = (socket, code, msg) => { socket.write(`HTTP/1.1 ${code} ${msg}\r\nConnection: close\r\n\r\n`); socket.destroy(); };

server.on('upgrade', async (req, socket, head) => {
  try {
    const url = new URL(req.url, 'http://x');
    if (url.pathname === '/ws/device') {
      const id = url.searchParams.get('id') || '';
      if (!/^[\w.-]{1,64}$/.test(id) || !safeEq(url.searchParams.get('token') || '', DEVICE_TOKEN))
        return reject(socket, 401, 'Unauthorized');
      wssDevice.handleUpgrade(req, socket, head, (ws) => { ws.deviceId = id; wssDevice.emit('connection', ws); });
    } else if (url.pathname === '/ws/ui') {
      const origin = req.headers.origin;
      // Chống trang lạ mở WebSocket bằng cookie của người dùng. So TÊN MIỀN, bỏ qua cổng:
      // reverse proxy (vd DSM nhận HTTPS cổng 3333) có thể bỏ ":3333" khỏi Host.
      if (origin) {
        const hostOnly = (h) => String(h || '').split(',')[0].trim().toLowerCase().replace(/:\d+$/, '');
        let oh; try { oh = new URL(origin).hostname.toLowerCase(); } catch { return reject(socket, 403, 'Forbidden'); }
        const ok = [req.headers.host, req.headers['x-forwarded-host']].some(h => h && hostOnly(h) === oh);
        if (!ok) { console.warn(`[ws/ui] từ chối Origin ${origin} (Host ${req.headers.host})`); return reject(socket, 403, 'Forbidden'); }
      }
      const u = await userFromToken(parseCookies(req.headers.cookie)[COOKIE]);
      if (!u) return reject(socket, 401, 'Unauthorized');
      const token = parseCookies(req.headers.cookie)[COOKIE];
      wssUi.handleUpgrade(req, socket, head, (ws) => { ws.user = u; ws.token = token; wssUi.emit('connection', ws); });
    } else socket.destroy();
  } catch (e) { console.error('[upgrade]', e.message); socket.destroy(); }
});

wssDevice.on('connection', async (ws) => {
  const id = ws.deviceId;
  const old = devices.get(id);
  if (old && old !== ws) old.terminate();
  devices.set(id, ws);
  ws.isAlive = true;
  console.log(`[device] ${id} connected`);
  // Tin nhắn đầu tiên của ESP32 phải đợi bước đăng ký thiết bị xong (tránh lỗi khóa ngoại)
  ws.ready = (async () => {
    await pool.query(
      `INSERT INTO devices(id, last_seen) VALUES($1, now())
       ON CONFLICT (id) DO UPDATE SET last_seen = now()`, [id]);
    broadcast({ type: 'device_status', device_id: id, online: true }, id);
    const pend = await pool.query("SELECT * FROM commands WHERE device_id=$1 AND status IN ('pending','sent') ORDER BY id", [id]);
    for (const row of pend.rows) await deliver(row);
  })().catch(e => console.error('[device init]', e.message));

  ws.on('pong', () => { ws.isAlive = true; });
  ws.on('message', async (raw) => {
    ws.isAlive = true;
    let m; try { m = JSON.parse(raw.toString()); } catch { return; }
    await ws.ready;
    try {
      if (m.type === 'hello') {
        await pool.query('UPDATE devices SET info=$2, last_seen=now() WHERE id=$1', [id, m.info || {}]);
        if (m.info && m.info.fw === spk.FW) await spk.pushConfig(id);   // loa vừa nối lại: gửi âm lượng hiện hành
      } else if (m.type === 'telemetry') {
        await pool.query('INSERT INTO telemetry(device_id, data) VALUES($1,$2)', [id, m.data || {}]);
        await pool.query('UPDATE devices SET last_seen=now() WHERE id=$1', [id]);
        broadcast({ type: 'telemetry', device_id: id, data: m.data, ts: new Date().toISOString() }, id);
      } else if (m.type === 'event') {
        await handleDeviceEvent(ws, id, m);
      } else if (m.type === 'ack') {
        const status = m.ok ? 'ok' : 'error';
        await pool.query('UPDATE commands SET status=$2, result=$3, acked_at=now() WHERE id=$1 AND device_id=$4',
          [m.id, status, m.result || null, id]);
        broadcast({ type: 'command_update', id: m.id, device_id: id, status, result: m.result || null }, id);
      }
    } catch (e) { console.error('[device msg]', e.message); }
  });
  ws.on('close', () => {
    if (devices.get(id) === ws) {
      devices.delete(id);
      console.log(`[device] ${id} disconnected`);
      broadcast({ type: 'device_status', device_id: id, online: false }, id);
    }
  });
});

// Trình duyệt chỉ NHẬN dữ liệu qua WebSocket; gửi lệnh đi qua REST để kiểm tra quyền
wssUi.on('connection', (ws) => {
  uiClients.add(ws);
  ws.send(JSON.stringify({ type: 'online_list', devices: [...devices.keys()].filter(d => canSee(ws.user, d)) }));
  ws.on('close', () => uiClients.delete(ws));
});

setInterval(() => {
  for (const ws of devices.values()) {
    if (!ws.isAlive) { ws.terminate(); continue; }
    ws.isAlive = false; ws.ping();
  }
}, 20000);

// ---------- Khởi tạo DB (idempotent, chạy được cả khi DB cũ đã có dữ liệu) ----------
async function migrate() {
  await pool.query(`
    CREATE TABLE IF NOT EXISTS users (
      id            SERIAL PRIMARY KEY,
      username      TEXT NOT NULL,
      password_hash TEXT NOT NULL,
      role          TEXT NOT NULL CHECK (role IN ('admin','operator','viewer')),
      active        BOOLEAN NOT NULL DEFAULT true,
      token_version INT NOT NULL DEFAULT 0,
      created_at    TIMESTAMPTZ NOT NULL DEFAULT now(),
      last_login    TIMESTAMPTZ
    );
    CREATE UNIQUE INDEX IF NOT EXISTS users_username_lower ON users (lower(username));
    ALTER TABLE users ADD COLUMN IF NOT EXISTS email TEXT;
    ALTER TABLE users ADD COLUMN IF NOT EXISTS full_name TEXT;
    CREATE UNIQUE INDEX IF NOT EXISTS users_email_lower ON users (lower(email)) WHERE email IS NOT NULL;
    CREATE TABLE IF NOT EXISTS user_devices (
      user_id   INT  NOT NULL REFERENCES users(id) ON DELETE CASCADE,
      device_id TEXT NOT NULL REFERENCES devices(id) ON DELETE CASCADE,
      PRIMARY KEY (user_id, device_id)
    );
    CREATE TABLE IF NOT EXISTS audit_log (
      id       BIGSERIAL PRIMARY KEY,
      ts       TIMESTAMPTZ NOT NULL DEFAULT now(),
      username TEXT,
      action   TEXT NOT NULL,
      detail   TEXT,
      ip       TEXT
    );
    ALTER TABLE commands ADD COLUMN IF NOT EXISTS user_name TEXT;
    CREATE TABLE IF NOT EXISTS shower_people (
      id         SERIAL PRIMARY KEY,
      card_uid   TEXT NOT NULL UNIQUE,
      name       TEXT NOT NULL,
      note       TEXT,
      active     BOOLEAN NOT NULL DEFAULT true,
      created_at TIMESTAMPTZ NOT NULL DEFAULT now()
    );
    CREATE TABLE IF NOT EXISTS shower_sessions (
      id          BIGSERIAL PRIMARY KEY,
      device_id   TEXT NOT NULL,
      sid         TEXT NOT NULL,
      stall       INT  NOT NULL,
      card_uid    TEXT,
      person_name TEXT,
      result      TEXT NOT NULL,
      water_s     REAL,
      target_s    REAL,
      fails       INT,
      started_at  TIMESTAMPTZ,
      ended_at    TIMESTAMPTZ NOT NULL DEFAULT now(),
      UNIQUE (device_id, sid)
    );
    CREATE INDEX IF NOT EXISTS idx_shower_sessions_ended ON shower_sessions(ended_at DESC);
    CREATE INDEX IF NOT EXISTS idx_shower_sessions_card ON shower_sessions(card_uid);
    CREATE TABLE IF NOT EXISTS sites (
      id         SERIAL PRIMARY KEY,
      name       TEXT NOT NULL,
      address    TEXT,
      note       TEXT,
      created_at TIMESTAMPTZ NOT NULL DEFAULT now()
    );
    CREATE TABLE IF NOT EXISTS rooms (
      id         SERIAL PRIMARY KEY,
      site_id    INT  NOT NULL REFERENCES sites(id) ON DELETE CASCADE,
      area       TEXT NOT NULL DEFAULT 'Chung',
      name       TEXT NOT NULL,
      note       TEXT,
      created_at TIMESTAMPTZ NOT NULL DEFAULT now()
    );
    ALTER TABLE devices ADD COLUMN IF NOT EXISTS room_id INT REFERENCES rooms(id) ON DELETE SET NULL;
    CREATE TABLE IF NOT EXISTS user_sites (
      user_id INT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
      site_id INT NOT NULL REFERENCES sites(id) ON DELETE CASCADE,
      PRIMARY KEY (user_id, site_id)
    );
    ALTER TABLE users ADD COLUMN IF NOT EXISTS notify_kinds TEXT[] NOT NULL DEFAULT '{stall_fail,session,door}';
    ALTER TABLE users ALTER COLUMN notify_kinds SET DEFAULT '{stall_fail,session,door,soap,device}';
    ALTER TABLE shower_sessions ADD COLUMN IF NOT EXISTS water_l REAL;
    ALTER TABLE shower_sessions ADD COLUMN IF NOT EXISTS target_l REAL;
    ALTER TABLE shower_sessions ADD COLUMN IF NOT EXISTS soap TEXT;
    ALTER TABLE shower_sessions ADD COLUMN IF NOT EXISTS grp INT;
    CREATE TABLE IF NOT EXISTS soap_events (
      id          BIGSERIAL PRIMARY KEY,
      device_id   TEXT NOT NULL,
      eid         TEXT NOT NULL,
      station     INT  NOT NULL,
      card_uid    TEXT,
      person_name TEXT,
      ok          BOOLEAN NOT NULL,
      sprayed_s   REAL,
      ts          TIMESTAMPTZ NOT NULL DEFAULT now(),
      UNIQUE (device_id, eid)
    );
    CREATE INDEX IF NOT EXISTS idx_soap_events_card ON soap_events(card_uid, ts DESC);
    CREATE TABLE IF NOT EXISTS group_cycles (
      id          BIGSERIAL PRIMARY KEY,
      device_id   TEXT NOT NULL,
      eid         TEXT NOT NULL,
      door        INT  NOT NULL,
      n_in        INT  NOT NULL,
      n_out       INT  NOT NULL DEFAULT 0,
      passes      INT  NOT NULL DEFAULT 0,
      fails       INT  NOT NULL DEFAULT 0,
      late        INT  NOT NULL DEFAULT 0,
      no_c1       INT  NOT NULL DEFAULT 0,
      forced      BOOLEAN NOT NULL DEFAULT false,
      released    BOOLEAN NOT NULL DEFAULT true,
      wait_s      INT,
      duration_s  INT,
      stalls_fail TEXT,
      end_reason  TEXT,
      started_at  TIMESTAMPTZ,
      ended_at    TIMESTAMPTZ NOT NULL DEFAULT now(),
      UNIQUE (device_id, eid)
    );
    CREATE INDEX IF NOT EXISTS idx_group_cycles_ended ON group_cycles(ended_at DESC);
    ALTER TABLE group_cycles ADD COLUMN IF NOT EXISTS early INT NOT NULL DEFAULT 0;
    CREATE TABLE IF NOT EXISTS device_events_seen (
      device_id TEXT NOT NULL,
      eid       TEXT NOT NULL,
      ts        TIMESTAMPTZ NOT NULL DEFAULT now(),
      PRIMARY KEY (device_id, eid)
    );
    CREATE TABLE IF NOT EXISTS notifications (
      id        BIGSERIAL PRIMARY KEY,
      ts        TIMESTAMPTZ NOT NULL DEFAULT now(),
      device_id TEXT,
      site_id   INT,
      room_id   INT,
      kind      TEXT NOT NULL,
      title     TEXT NOT NULL,
      body      TEXT,
      data      JSONB NOT NULL DEFAULT '{}'::jsonb
    );
    CREATE INDEX IF NOT EXISTS idx_notifications_dev ON notifications(device_id, id DESC);
    CREATE TABLE IF NOT EXISTS push_subs (
      id         SERIAL PRIMARY KEY,
      user_id    INT  NOT NULL REFERENCES users(id) ON DELETE CASCADE,
      endpoint   TEXT NOT NULL UNIQUE,
      p256dh     TEXT NOT NULL,
      auth       TEXT NOT NULL,
      ua         TEXT,
      created_at TIMESTAMPTZ NOT NULL DEFAULT now()
    );
    CREATE TABLE IF NOT EXISTS door_events (
      id          BIGSERIAL PRIMARY KEY,
      device_id   TEXT NOT NULL,
      eid         TEXT NOT NULL,
      door        TEXT NOT NULL DEFAULT 'sach',
      card_uid    TEXT,
      person_name TEXT,
      allowed     BOOLEAN NOT NULL,
      reason      TEXT,
      ts          TIMESTAMPTZ NOT NULL DEFAULT now(),
      UNIQUE (device_id, eid)
    );
    CREATE INDEX IF NOT EXISTS idx_door_events_ts ON door_events(ts DESC);
    CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value JSONB NOT NULL);
  `);
  const n = (await pool.query('SELECT count(*)::int AS n FROM users')).rows[0].n;
  if (n === 0) {
    const name = process.env.ADMIN_USER || 'admin';
    let pass = process.env.ADMIN_PASSWORD || '';
    let generated = false;
    if (!passOk(pass)) { pass = crypto.randomBytes(9).toString('base64url'); generated = true; }
    await pool.query("INSERT INTO users(username, password_hash, role) VALUES($1,$2,'admin')", [name, await bcrypt.hash(pass, 10)]);
    console.log('==============================================');
    console.log(` Đã tạo tài khoản quản trị: ${name}`);
    if (generated) console.log(` Mật khẩu tạm (chỉ hiện một lần): ${pass}`);
    console.log(' Hãy đăng nhập và đổi mật khẩu ngay.');
    console.log('==============================================');
  }
  await pool.query("DELETE FROM audit_log WHERE ts < now() - interval '180 days'");
  await pool.query("DELETE FROM notifications WHERE ts < now() - interval '90 days'");
  await pool.query("DELETE FROM device_events_seen WHERE ts < now() - interval '60 days'");
  // Một lần: bật 2 loại thông báo mới (xà phòng, mất kết nối thiết bị) cho tài khoản đã có
  const mig = await pool.query("INSERT INTO settings(key, value) VALUES('notify_v2', 'true') ON CONFLICT DO NOTHING");
  if (mig.rowCount) await pool.query("UPDATE users SET notify_kinds = notify_kinds || '{soap,device}'::text[] WHERE NOT ('soap' = ANY(notify_kinds))");
}

(async () => {
  for (let i = 0; i < 20; i++) {
    try { await pool.query('SELECT 1'); break; }
    catch { console.log('Đợi database...'); await new Promise(r => setTimeout(r, 2000)); }
  }
  await migrate();
  await spk.migrate();
  await initPush().catch(e => console.error('[push] không khởi tạo được Web Push:', e.message));
  server.listen(PORT, () => console.log(`Backend chạy ở cổng ${PORT}`));
})().catch(e => { console.error(e); process.exit(1); });
