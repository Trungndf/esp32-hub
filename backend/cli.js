// Đặt lại mật khẩu khi quên:
//   docker compose exec backend node cli.js reset-password <tên> <mật khẩu mới>
const bcrypt = require('bcryptjs');
const { Pool } = require('pg');
const [, , cmd, user, pass] = process.argv;
if (cmd !== 'reset-password' || !user || !pass || pass.length < 8) {
  console.log('Dùng: node cli.js reset-password <tên đăng nhập> <mật khẩu mới, tối thiểu 8 ký tự>');
  process.exit(1);
}
(async () => {
  const pool = new Pool({ connectionString: process.env.DATABASE_URL });
  const h = await bcrypt.hash(pass, 10);
  const r = await pool.query(
    'UPDATE users SET password_hash=$2, token_version=token_version+1, active=true WHERE lower(username)=lower($1)',
    [user, h]);
  console.log(r.rowCount ? 'Đã đặt lại mật khẩu (và kích hoạt lại tài khoản).' : 'Không tìm thấy tài khoản.');
  await pool.end();
})();
