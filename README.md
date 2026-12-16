# ESP32-S3 Hub

Web server Docker Compose kết nối 2 chiều với ESP32-S3 N16R8.

    ESP32 ⇄ WebSocket ⇄ nginx (frontend) ⇄ Node.js (backend) ⇄ PostgreSQL
    Trình duyệt ⇄ WebSocket ⇄ nginx ⇄ backend

## Chạy server
1. Sửa `.env`: mật khẩu DB, `DEVICE_TOKEN`, `JWT_SECRET` (`openssl rand -hex 32`), `ADMIN_USER`, `ADMIN_PASSWORD`, `WEB_PORT`.
2. `docker compose up -d --build`
3. Mở `http://<IP-máy>:8080` và đăng nhập bằng tài khoản admin.
   - Nếu để trống `ADMIN_PASSWORD`, mật khẩu tạm được in ra log lần khởi động đầu: `docker compose logs backend`.
   - Tài khoản admin chỉ được tạo khi bảng `users` còn trống. Đang chạy bản cũ thì cứ `docker compose up -d --build`, bảng mới tự được thêm, dữ liệu cũ giữ nguyên.

## Phân quyền
| Vai trò | Xem dữ liệu | Gửi lệnh | Quản trị (người dùng, thiết bị, nhật ký) |
|---|---|---|---|
| Quản trị viên (`admin`) | Mọi thiết bị | Có | Có |
| Điều khiển (`operator`) | Thiết bị được gán | Có | Không |
| Chỉ xem (`viewer`) | Thiết bị được gán | Không | Không |

- Thiết bị mới kết nối chỉ admin thấy, cho đến khi được gán cho người dùng (Quản trị → Sửa người dùng).
- Khóa, đổi vai trò, đổi mật khẩu hoặc đổi thiết bị được gán sẽ có hiệu lực ngay (buộc kết nối realtime của người đó đăng nhập lại).
- Đăng nhập sai 5 lần sẽ bị khóa 5 phút (theo IP + tên đăng nhập).
- Hệ thống luôn giữ ít nhất một admin hoạt động; admin không thể tự khóa, tự hạ quyền hay tự xóa mình.
- Mọi đăng nhập, lệnh điều khiển và thay đổi quản trị đều ghi vào nhật ký (giữ 180 ngày).

### Quên mật khẩu admin
    docker compose exec backend node cli.js reset-password admin MatKhauMoi123

## Nạp firmware ngay trên web (tab "Nạp firmware", chỉ admin)
1. Cắm ESP32-S3 vào máy đang mở trang web bằng cáp USB (dữ liệu).
2. Mở tab **Nạp firmware** → *Chọn cổng và kết nối* → chọn firmware demo → điền WiFi và địa chỉ server → *Nạp firmware*.
3. WiFi, địa chỉ server, token, ID thiết bị được ghi vào phân vùng `hubcfg` của flash, nên **không cần sửa code hay biên dịch lại**.
   Board khởi động xong sẽ tự xuất hiện ở tab Giám sát.

Yêu cầu: Chrome hoặc Edge bản desktop. Web Serial chỉ chạy trên **HTTPS hoặc `http://localhost`**. Nếu mở bằng `http://IP-LAN:8080` thì trình duyệt sẽ chặn. Có ba cách xử lý:
- mở trang bằng `http://localhost:8080` trên chính máy chạy Docker (ô địa chỉ server vẫn phải nhập IP LAN, không dùng localhost);
- bật HTTPS với Caddy (khi đưa lên tên miền);
- hoặc thêm địa chỉ vào `chrome://flags/#unsafely-treat-insecure-origin-as-secure`.

### Firmware demo (thư mục `firmware/demos`)
| Demo | Nội dung |
|---|---|
| `01_blink_rgb` | Chạy độc lập, LED RGB cầu vồng, in thông tin chip/PSRAM ra Serial |
| `02_hub_basic` | Telemetry (nhiệt độ chip, RSSI, heap, PSRAM, uptime) + lệnh relay, rgb, interval, reboot |
| `03_hub_wifi_scan` | Quét WiFi nền, gửi số mạng/mạng mạnh nhất; ví dụ dữ liệu và lệnh riêng (`scan`) |

Các demo dùng thư viện `firmware/libraries/HubClient` (WebSocket 2 chiều, tự kết nối lại, đọc cấu hình từ `hubcfg`).
File `.bin` dựng sẵn nằm ở `frontend/firmware/` cùng `catalog.json`.

### Tự sửa / thêm demo
1. Cài `arduino-cli`, core `esp32:esp32`, thư viện `WebSockets` (Links2004) và `ArduinoJson` v7, `pip install esptool`.
2. Sửa hoặc thêm thư mục trong `firmware/demos/<tên>/` gồm `<tên>.ino`, `partitions.csv` (copy từ demo có sẵn, giữ phân vùng `hubcfg` ở 0x610000) và `demo.json`.
3. Chạy `firmware/build.sh`: biên dịch, gộp thành ảnh flash đầy đủ và cập nhật `frontend/firmware/catalog.json`. Tải lại trang web là thấy firmware mới.

Bản dựng sẵn được biên dịch với core ESP32 Arduino 2.0.9, tùy chọn: ESP32S3 Dev Module, Flash 16MB, PSRAM OPI, USB CDC On Boot. Mã nguồn cũng biên dịch được trên core 3.x.

## Giao thức JSON
ESP32 → server:
- `{"type":"hello","info":{"chip","flash_mb","psram_mb","ip","fw","fw_ver"}}`
- `{"type":"telemetry","data":{"temp":..,"rssi":..}}`
- `{"type":"ack","id":<id lệnh>,"ok":true}`

Server → ESP32:
- `{"type":"command","id":12,"command":"relay","payload":{"on":true}}`

Lệnh cho phép (server kiểm tra tham số): `relay`, `rgb`, `interval`, `reboot`, `scan`. Thêm lệnh mới ở `COMMANDS` trong `backend/server.js` và `hub.onCommand()` trong firmware.

## API REST
Cần đăng nhập (cookie phiên `POST /api/auth/login`). Phía ESP32 vẫn dùng `DEVICE_TOKEN`.
- `GET  /api/devices`, `GET /api/telemetry?device=...&limit=100`, `GET /api/commands?device=...`
- `POST /api/command` `{"device_id":"esp32s3-01","command":"relay","payload":{"on":true}}` (admin/operator)
- Lệnh và tham số hợp lệ: `relay {on:bool}`, `rgb {r,g,b: 0-255}`, `interval {ms: 500-600000}`, `reboot {}`, `scan {}`
- Quản trị (admin): `/api/admin/users`, `/api/admin/devices/:id`, `/api/admin/audit`

Lệnh gửi khi ESP32 offline sẽ được lưu ở trạng thái `pending` và gửi lại khi thiết bị kết nối.
