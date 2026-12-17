const express = require('express');
const http = require('http');
const crypto = require('crypto');
const bcrypt = require('bcryptjs');
const jwt = require('jsonwebtoken');
const { WebSocketServer } = require('ws');
const { Pool, types } = require('pg');
types.setTypeParser(20, (v) => parseInt(v, 10)); // BIGSERIAL -> số (firmware cần id dạng số)

const PORT = 3000;
const DEVICE_TOKEN = process.env.DEVICE_TOKEN || '';
const COOKIE = 'hub_session';
const SESSION_HOURS = 12;
const ROLES = ['admin', 'operator', 'viewer'];

let JWT_SECRET = process.env.JWT_SECRET || '';
if (JWT_SECRET.length < 16) {
  JWT_SECRET = crypto.randomBytes(32).toString('hex');
  console.warn('[!] JWT_SECRET chưa đặt (hoặc quá ngắn): dùng khóa ngẫu nhiên, phiên đăng nhập sẽ mất khi restart.');
}

const pool = new Pool({ connectionString: process.env.DATABASE_URL });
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
  const r = await pool.query('SELECT id, username, role, active, token_version FROM users WHERE id=$1', [p.uid]);
  const u = r.rows[0];
  if (!u || !u.active || u.token_version !== p.tv) return null;
  if (u.role === 'admin') u.devices = null; // null = toàn quyền mọi thiết bị
  else {
    const d = await pool.query('SELECT device_id FROM user_devices WHERE user_id=$1', [u.id]);
    u.devices = new Set(d.rows.map(x => x.device_id));
  }
  return u;
}
const canSee = (u, dev) => u.devices === null || u.devices.has(dev);

const auth = (...roles) => wrap(async (req, res, next) => {
  const u = await userFromToken(parseCookies(req.headers.cookie)[COOKIE]);
  if (!u) return res.status(401).json({ error: 'Chưa đăng nhập hoặc phiên đã hết hạn' });
  if (roles.length && !roles.includes(u.role)) return res.status(403).json({ error: 'Không đủ quyền' });
  req.user = u; next();
});

function setSession(req, res, u) {
  const token = jwt.sign({ uid: u.id, tv: u.token_version }, JWT_SECRET, { expiresIn: SESSION_HOURS + 'h' });
  res.cookie(COOKIE, token, { httpOnly: true, sameSite: 'strict', secure: req.secure, maxAge: SESSION_HOURS * 3600e3, path: '/' });
}

// Chặn dò mật khẩu: 5 lần sai -> khóa 5 phút (theo IP + tên đăng nhập)
const fails = new Map();
setInterval(() => { const n = Date.now(); for (const [k, v] of fails) if (v.until < n && v.n === 0) fails.delete(k); }, 600e3);

const passOk = (p) => typeof p === 'string' && p.length >= 8 && p.length <= 128;
const nameOk = (n) => typeof n === 'string' && /^[a-zA-Z0-9_.-]{3,32}$/.test(n);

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

// ---------- Gửi lệnh xuống ESP32 ----------
async function deliver(row) {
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
  relay:    (p) => typeof p.on === 'boolean' ? { on: p.on } : null,
  rgb:      (p) => int(p.r, 0, 255) && int(p.g, 0, 255) && int(p.b, 0, 255) ? { r: p.r, g: p.g, b: p.b } : null,
  interval: (p) => int(p.ms, 500, 600000) ? { ms: p.ms } : null,
  reboot:   () => ({}),
  scan:     () => ({}),   // demo hub-wifi-scan
  // demo shower-control
  shower_target: (p) => typeof p.liters === 'number' && p.liters >= 1 && p.liters <= 500 ? { liters: Math.round(p.liters * 10) / 10 } : null,
  shower_reset:  (p) => p.stall === undefined ? { stall: 0 } : int(p.stall, 0, 7) ? { stall: p.stall } : null,
  shower_config: (p) => {   // mốc thời gian ô tắm (giây); gửi mục nào thì đổi mục đó
    const LIM = { target_s: [1, 500], nopres_s: [0.5, 60], session_end_s: [5, 600], fail_repeat_s: [3, 120], card_repeat_s: [3, 120] };
    const out = {};
    for (const [k, [lo, hi]] of Object.entries(LIM)) {
      if (p[k] === undefined) continue;
      if (typeof p[k] !== 'number' || !Number.isFinite(p[k]) || p[k] < lo || p[k] > hi) return null;
      out[k] = Math.round(p[k] * 10) / 10;
    }
    return Object.keys(out).length ? out : null;
  },
};

// ---------- API: xác thực ----------
app.get('/api/health', (_, res) => res.json({ ok: true }));

app.post('/api/auth/login', wrap(async (req, res) => {
  const { username = '', password = '' } = req.body || {};
  const key = req.ip + '|' + String(username).toLowerCase();
  const f = fails.get(key);
  if (f && f.until > Date.now()) {
    return res.status(429).json({ error: `Thử sai quá nhiều lần, hãy thử lại sau ${Math.ceil((f.until - Date.now()) / 60000)} phút` });
  }
  const r = await pool.query('SELECT * FROM users WHERE lower(username)=lower($1)', [String(username)]);
  const u = r.rows[0];
  const ok = await bcrypt.compare(String(password), u ? u.password_hash : DUMMY_HASH);
  if (!u || !ok || !u.active) {
    const cur = fails.get(key) || { n: 0, until: 0 };
    cur.n++;
    if (cur.n >= 5) { cur.until = Date.now() + 5 * 60e3; cur.n = 0; }
    fails.set(key, cur);
    audit(String(username).slice(0, 32), 'login_failed', null, req.ip);
    return res.status(401).json({ error: 'Sai tên đăng nhập hoặc mật khẩu' });
  }
  fails.delete(key);
  await pool.query('UPDATE users SET last_login=now() WHERE id=$1', [u.id]);
  setSession(req, res, u);
  audit(u.username, 'login', null, req.ip);
  res.json({ id: u.id, username: u.username, role: u.role });
}));

app.post('/api/auth/logout', (req, res) => {
  res.clearCookie(COOKIE, { path: '/' });
  res.json({ ok: true });
});

app.get('/api/auth/me', auth(), (req, res) => {
  const { id, username, role } = req.user;
  res.json({ id, username, role });
});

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
    SELECT d.id, d.name, d.info, d.last_seen,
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

async function setUserDevices(client, uid, list) {
  await client.query('DELETE FROM user_devices WHERE user_id=$1', [uid]);
  for (const d of [...new Set(list)].slice(0, 500)) {
    await client.query('INSERT INTO devices(id) VALUES($1) ON CONFLICT DO NOTHING', [String(d)]);
    await client.query('INSERT INTO user_devices(user_id, device_id) VALUES($1,$2)', [uid, String(d)]);
  }
}

app.get('/api/admin/users', admin, wrap(async (_, res) => {
  const r = await pool.query(`
    SELECT u.id, u.username, u.role, u.active, u.created_at, u.last_login,
      COALESCE(array_agg(ud.device_id) FILTER (WHERE ud.device_id IS NOT NULL), '{}') AS devices
    FROM users u LEFT JOIN user_devices ud ON ud.user_id = u.id
    GROUP BY u.id ORDER BY u.id`);
  res.json(r.rows);
}));

app.post('/api/admin/users', admin, wrap(async (req, res) => {
  const { username, password, role, devices: devs = [] } = req.body || {};
  if (!nameOk(username)) return res.status(400).json({ error: 'Tên đăng nhập 3-32 ký tự: chữ, số, _ . -' });
  if (!passOk(password)) return res.status(400).json({ error: 'Mật khẩu phải từ 8 đến 128 ký tự' });
  if (!ROLES.includes(role)) return res.status(400).json({ error: 'Vai trò không hợp lệ' });
  if (!Array.isArray(devs)) return res.status(400).json({ error: 'Danh sách thiết bị không hợp lệ' });
  const client = await pool.connect();
  try {
    await client.query('BEGIN');
    const ex = await client.query('SELECT 1 FROM users WHERE lower(username)=lower($1)', [username]);
    if (ex.rowCount) { await client.query('ROLLBACK'); return res.status(409).json({ error: 'Tên đăng nhập đã tồn tại' }); }
    const r = await client.query('INSERT INTO users(username, password_hash, role) VALUES($1,$2,$3) RETURNING id',
      [username, await bcrypt.hash(password, 10), role]);
    if (role !== 'admin') await setUserDevices(client, r.rows[0].id, devs);
    await client.query('COMMIT');
    audit(req.user.username, 'user_create', `${username} (${role})`, req.ip);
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
  const { role = t.role, active = t.active, password, devices: devs } = req.body || {};
  if (!ROLES.includes(role) || typeof active !== 'boolean') return res.status(400).json({ error: 'Dữ liệu không hợp lệ' });
  if (password !== undefined && password !== '' && !passOk(password)) return res.status(400).json({ error: 'Mật khẩu phải từ 8 đến 128 ký tự' });
  if (devs !== undefined && !Array.isArray(devs)) return res.status(400).json({ error: 'Danh sách thiết bị không hợp lệ' });
  const losesAdmin = t.role === 'admin' && t.active && (role !== 'admin' || !active);
  if (losesAdmin) {
    if (id === req.user.id) return res.status(400).json({ error: 'Không thể tự hạ quyền hoặc khóa chính mình' });
    if (!(await otherActiveAdmins(id))) return res.status(400).json({ error: 'Phải còn ít nhất một quản trị viên hoạt động' });
  }
  const client = await pool.connect();
  try {
    await client.query('BEGIN');
    await client.query('UPDATE users SET role=$2, active=$3 WHERE id=$1', [id, role, active]);
    if (password) await client.query('UPDATE users SET password_hash=$2, token_version=token_version+1 WHERE id=$1',
      [id, await bcrypt.hash(password, 10)]);
    if (devs !== undefined) await setUserDevices(client, id, role === 'admin' ? [] : devs);
    await client.query('COMMIT');
  } catch (e) { await client.query('ROLLBACK'); throw e; } finally { client.release(); }
  kickUser(id);
  audit(req.user.username, 'user_update', `${t.username}: role=${role} active=${active}${password ? ' +đổi mật khẩu' : ''}${devs ? ' +gán thiết bị' : ''}`, req.ip);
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
  const name = String((req.body || {}).name || '').trim().slice(0, 64);
  const r = await pool.query('UPDATE devices SET name=$2 WHERE id=$1', [req.params.id, name || null]);
  if (!r.rowCount) return res.status(404).json({ error: 'Không tìm thấy thiết bị' });
  audit(req.user.username, 'device_rename', `${req.params.id} -> ${name}`, req.ip);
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

// ---------- Demo tắm: người dùng thẻ RFID + lượt tắm ----------
const UID_RE = /^[0-9A-F]{4,20}$/;
const RESULTS = ['dat', 'khong_dat', 'chua_dat'];
const recentTaps = [];   // thẻ vừa quẹt (giữ trong RAM, 50 lần gần nhất) để đăng ký thẻ mới
const num = (v, lo, hi) => typeof v === 'number' && Number.isFinite(v) && v >= lo && v <= hi;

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
    const r = await pool.query(`
      INSERT INTO shower_sessions(device_id, sid, stall, card_uid, person_name, result, water_s, target_s, fails, ended_at, started_at)
      VALUES($1,$2,$3,$4,$5,$6,$7,$8,$9, now() - make_interval(secs => $10::float8), now() - make_interval(secs => $10::float8 + $11::float8))
      ON CONFLICT (device_id, sid) DO NOTHING RETURNING *`,
      [devId, sid, m.stall, uid || null, p ? p.name : null, m.result,
       num(m.water_s, 0, 1e6) ? m.water_s : 0, num(m.target_s, 0, 1e6) ? m.target_s : 0,
       int(m.fails, 0, 10000) ? m.fails : 0, ago, dur]);
    ws.send(JSON.stringify({ type: 'event_ack', sid }));   // kể cả khi trùng: thiết bị bỏ khỏi hàng đợi
    if (r.rowCount) broadcast({ type: 'shower_session', ...r.rows[0] }, devId);
  }
}

async function listSessions(req, limit) {
  const q = req.query, w = [], v = [];
  const add = (cond, ...vals) => { let c = cond; for (const val of vals) { v.push(val); c = c.replace('?', '$' + v.length); } w.push(c); };
  if (req.user.devices !== null) add('s.device_id = ANY(?)', [...req.user.devices]);
  if (q.device) add('s.device_id = ?', String(q.device));
  if (/^\d{4}-\d{2}-\d{2}$/.test(q.from || '')) add('s.ended_at >= ?::date', q.from);
  if (/^\d{4}-\d{2}-\d{2}$/.test(q.to || '')) add("s.ended_at < ?::date + interval '1 day'", q.to);
  if (RESULTS.includes(q.result)) add('s.result = ?', q.result);
  if (q.q) { const t = '%' + String(q.q).slice(0, 64) + '%'; add("(COALESCE(p.name, s.person_name, '') ILIKE ? OR COALESCE(s.card_uid, '') ILIKE ?)", t, t); }
  v.push(limit);
  const r = await pool.query(`
    SELECT s.id, s.device_id, d.name AS device_name, s.stall, s.card_uid, COALESCE(s.person_name, p.name) AS person_name,
           s.result, s.water_s, s.target_s, s.fails, s.started_at, s.ended_at
    FROM shower_sessions s LEFT JOIN shower_people p ON p.card_uid = s.card_uid LEFT JOIN devices d ON d.id = s.device_id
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
  const lines = [['Thời gian vào', 'Thời gian ra', 'Người tắm', 'Mã thẻ', 'Thiết bị', 'Ô', 'Kết quả', 'Nước đã tính', 'Mức cần đạt', 'Số lần vi phạm']]
    .concat(rows.map(r => [fmtT(r.started_at), fmtT(r.ended_at), r.person_name || (r.card_uid ? 'Thẻ chưa đăng ký' : 'Không quẹt thẻ'),
      r.card_uid || '', r.device_name || r.device_id, r.stall, RESULT_VI[r.result] || r.result, r.water_s, r.target_s, r.fails]));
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
      if (origin) { try { if (new URL(origin).host !== req.headers.host) return reject(socket, 403, 'Forbidden'); } catch { return reject(socket, 403, 'Forbidden'); } }
      const u = await userFromToken(parseCookies(req.headers.cookie)[COOKIE]);
      if (!u) return reject(socket, 401, 'Unauthorized');
      wssUi.handleUpgrade(req, socket, head, (ws) => { ws.user = u; wssUi.emit('connection', ws); });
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
}

(async () => {
  for (let i = 0; i < 20; i++) {
    try { await pool.query('SELECT 1'); break; }
    catch { console.log('Đợi database...'); await new Promise(r => setTimeout(r, 2000)); }
  }
  await migrate();
  server.listen(PORT, () => console.log(`Backend chạy ở cổng ${PORT}`));
})().catch(e => { console.error(e); process.exit(1); });
