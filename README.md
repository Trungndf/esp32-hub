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

## Site, khu và phòng tắm
Quản trị → **Site, khu và phòng tắm**:
1. Thêm site (vd "Trại 1", có địa chỉ).
2. Trong mỗi site thêm phòng tắm, mỗi phòng thuộc một **khu** (vd "Khu nái / Phòng tắm 1", "Khu cách ly / Phòng tắm 2"). Số site, khu, phòng không giới hạn.
3. Ở bảng **Thiết bị**, chọn phòng tắm cho từng bộ trung tâm (thiết bị Hub của phòng). Các ô tắm, lượt tắm, lượt quẹt thẻ cửa khu sạch của thiết bị sẽ thuộc phòng đó.
4. Sửa người dùng → tick **Site được xem**.

Xóa site/phòng không xóa thiết bị hay lượt tắm, chỉ bỏ gán phòng.

## App điện thoại (PWA) và thông báo
Mở `https://<tên-miền>/app.html` (nút **📱 App** ở góc trang Hub):
- **Tổng quan:** chọn site, xem từng khu → phòng tắm → ô (đang tắm, đạt, không đạt, ai đang ở ô), số lượt / đạt / vi phạm hôm nay.
- **Thông báo:** ô tắm **không đạt**, **lượt tắm hoàn thành** (đạt / không đạt / chưa đủ nước), **quẹt thẻ vào khu sạch** (được mở / bị từ chối). Chỉ gửi cho người có quyền xem site đó (và admin).
- **Lịch sử:** lượt tắm và lượt vào khu sạch theo ngày.
- **Cài đặt:** bật thông báo trên máy này, chọn loại thông báo muốn nhận, gửi thử.

Cài lên điện thoại:
- **Android (Chrome):** mở app.html → menu ⋮ → *Cài đặt ứng dụng* (hoặc nút Cài đặt trong tab Cài đặt).
- **iPhone (iOS 16.4+):** mở bằng Safari → nút Chia sẻ → *Thêm vào MH chính* → mở app từ màn hình chính → Cài đặt → *Bật thông báo*.

Lưu ý:
- **Thông báo đẩy cần HTTPS** (tên miền + Caddy). Qua `http://<IP-LAN>` app vẫn xem được và nhận thông báo khi đang mở, nhưng không nhận khi đóng app.
- Khóa Web Push (VAPID) tự sinh lần đầu và lưu trong DB; đặt `VAPID_SUBJECT=mailto:<email của bạn>` trong `.env`.
- Đăng nhập trên app có tùy chọn ghi nhớ 30 ngày. Thông báo cũ hơn 90 ngày tự xóa.

## Phân quyền
| Vai trò | Xem dữ liệu | Gửi lệnh | Quản trị (người dùng, thiết bị, nhật ký) |
|---|---|---|---|
| Quản trị viên (`admin`) | Mọi thiết bị | Có | Có |
| Điều khiển (`operator`) | Site và thiết bị được gán | Có | Không |
| Chỉ xem (`viewer`) | Site và thiết bị được gán | Không | Không |

- **Theo site:** gán site cho người dùng (Quản trị → Sửa người dùng → Site được xem) thì người đó thấy mọi phòng tắm, thiết bị, lượt tắm, lượt vào khu sạch của site và nhận thông báo của site trên app. Vẫn gán được thiết bị riêng lẻ như trước.

- Thiết bị mới kết nối chỉ admin thấy, cho đến khi được gán cho người dùng (Quản trị → Sửa người dùng).
- Khóa, đổi vai trò, đổi mật khẩu hoặc đổi thiết bị được gán sẽ có hiệu lực ngay (buộc kết nối realtime của người đó đăng nhập lại).
- Đăng nhập sai 5 lần sẽ bị khóa 5 phút (theo IP + tên đăng nhập).
- Hệ thống luôn giữ ít nhất một admin hoạt động; admin không thể tự khóa, tự hạ quyền hay tự xóa mình.
- Mọi đăng nhập, lệnh điều khiển và thay đổi quản trị đều ghi vào nhật ký (giữ 180 ngày).

### Quên mật khẩu admin
    docker compose exec backend node cli.js reset-password admin MatKhauMoi123

## Nạp firmware ngay trên web (tab "Nạp firmware", chỉ admin)
Hỗ trợ **ESP32, ESP32-S2, ESP32-S3 và ESP32-C3**. Trang tự nhận dạng chip, dung lượng flash và PSRAM, rồi chọn đúng bản dựng.

1. Cắm board vào máy đang mở trang web bằng cáp USB (có dữ liệu).
2. Mở tab **Nạp firmware** → *Chọn cổng và kết nối*. Trang hiện chip, flash, PSRAM, MAC.
3. Chọn nguồn firmware:
   - **Firmware demo có sẵn:** kiểm tra lại "Loại board" (tự chọn theo chip), chọn demo, điền WiFi, địa chỉ server, ID thiết bị, chân LED/relay.
   - **File .bin của bạn:** chọn một hoặc nhiều file. Trang tự đoán loại file (ảnh gộp, bootloader, partitions, app) từ nội dung và tên file rồi điền địa chỉ theo chip. Địa chỉ sửa được, phải chia hết cho 0x1000.
4. Bấm *Nạp firmware*. Ngoài ra có nút *Khởi động lại board* và *Xóa toàn bộ flash*.

WiFi, địa chỉ server, token, ID thiết bị được ghi vào phân vùng `hubcfg` trong flash khi nạp demo, nên **không cần sửa code hay biên dịch lại**. Board khởi động xong sẽ tự xuất hiện ở tab Giám sát, kèm loại chip và firmware.

Các lớp bảo vệ khi nạp:
- Kiểm tra SHA-256 của demo trước khi nạp.
- Từ chối ảnh dành cho chip khác (đọc mã chip trong header ảnh), file không phải ảnh firmware ESP32 (thiếu byte 0xE9), ảnh vượt dung lượng flash hoặc chồng lên nhau.
- Chặn chân GPIO không dùng được: chân nối flash/PSRAM, chân chỉ đọc của ESP32 (34-39), chân PSRAM octal của S3 N16R8 (35-37).
- Firmware tùy chọn không ghi cấu hình Hub, vì bảng phân vùng do bạn quyết định.

Yêu cầu: Chrome hoặc Edge bản desktop. Web Serial chỉ chạy trên **HTTPS hoặc `http://localhost`**. Nếu mở bằng `http://IP-LAN:8080` thì trình duyệt sẽ chặn. Có ba cách xử lý:
- mở trang bằng `http://localhost:8080` trên chính máy chạy Docker (ô địa chỉ server vẫn phải nhập IP LAN, không dùng localhost);
- bật HTTPS với Caddy (khi đưa lên tên miền);
- hoặc thêm địa chỉ vào `chrome://flags/#unsafely-treat-insecure-origin-as-secure`.

Các dòng chip khác (C6, H2, P4...) chưa có demo dựng sẵn, nhưng vẫn nạp được file .bin của bạn.

### Các loại board dựng sẵn
| Loại board | Flash | PSRAM | Ghi chú |
|---|---|---|---|
| ESP32-S3 N16R8 | 16MB | OPI | Chọn tự động khi chip có PSRAM và flash 16MB |
| ESP32-S3 khác | từ 4MB | không | N4, N8... |
| ESP32 (DevKit/WROOM/WROVER) | từ 4MB | không | LED thường GPIO2 |
| ESP32-S2 | từ 4MB | không | LED RGB GPIO18 (Saola-1) |
| ESP32-C3 | từ 4MB | không | LED RGB GPIO8 (DevKitM-1); board dùng LED thường thì chọn "LED thường" |

Bản dựng "từ 4MB" chạy trên board flash lớn hơn nhưng chỉ dùng 4MB đầu.

### Firmware demo (thư mục `firmware/demos`)
| Demo | Nội dung |
|---|---|
| `01_blink_rgb` | Chạy độc lập: LED RGB cầu vồng (hoặc LED thường nhấp nháy), in thông tin chip/PSRAM/MAC ra Serial |
| `02_hub_basic` | Telemetry (nhiệt độ chip, RSSI, heap, PSRAM, uptime) + lệnh relay, rgb, interval, reboot |
| `03_hub_wifi_scan` | Quét WiFi nền, gửi số mạng/mạng mạnh nhất; ví dụ dữ liệu và lệnh riêng (`scan`) |
| `04_shower_control` | Hệ thống tắm có kiểm soát (chỉ ESP32-S3): lưu lượng YF-S201 + radar RD-03 + loa I2S MAX98357A. Xem mục bên dưới |
| `05_shower_button` | Bản mô phỏng 6 ô tắm bằng công tắc + định danh người tắm bằng thẻ RFID RC522 (chỉ ESP32-S3 N16R8). Xem mục bên dưới |

Các demo dùng thư viện `firmware/libraries/HubClient` (WebSocket 2 chiều, tự kết nối lại, đọc cấu hình từ `hubcfg`, tự chọn LED theo chip).
File `.bin` dựng sẵn nằm ở `frontend/firmware/` cùng `catalog.json` (18 file: 3 demo x 5 loại board + demo 04 x 2 loại ESP32-S3 + demo 05 cho N16R8). `demo.json` có thể giới hạn loại board bằng khóa `targets`.

### Demo hệ thống tắm có kiểm soát (`04_shower_control`)
- Nước chỉ được tính khi radar thấy có người trong ô. Nước chảy khi không có người vượt 0,5 L → loa báo "Tắm không đạt, vui lòng tắm lại", lượng đã tính về 0, nhắc lại mỗi 15 s nếu vẫn xả. Đủ lượng cài đặt (mặc định 20 L) → loa báo "Tắm đạt". Không nước, không người 60 s → kết thúc lượt.
- Đấu nối (sửa trong `shower_config.h`): radar RD-03 chân OT1 → GPIO4, YF-S201 dây vàng → GPIO5 (YF-S201 cấp 5 V), MAX98357A BCLK/LRC/DIN → GPIO40/41/42. Demo không dùng chân relay. Tối đa 7 ô (`STALL_COUNT`).
- Tab Giám sát hiện trạng thái ô, có người, lít đã tính / cần đạt, lưu lượng, số lần đạt/không đạt (gửi ngay khi trạng thái đổi). Ô "Lượng nước cần đạt" và nút "Reset lượt tắm" ở khung Điều khiển. Lượng cài đặt được lưu trong flash.
- Mất WiFi hoặc chưa cấu hình Hub thì hệ thống vẫn chạy độc lập. Có lệnh Serial 115200: `status`, `target 25`, `nopres 0.5`, `k 7.5`, `reset`, `play fail`.
- Câu thông báo giọng Google nhúng trong firmware, xem mục "Giọng thông báo" bên dưới.

### Demo tắm bản công tắc + thẻ RFID, 6 ô (`05_shower_button`)
Cùng logic với demo 04 nhưng thay cảm biến bằng công tắc (nối giữa chân và GND, không cần điện trở), 6 ô tắm đánh số 1-6, và định danh người tắm bằng thẻ RFID.
Sơ đồ nguyên lý: [`docs/so_do_nguyen_ly_6_o_rfid.pdf`](docs/so_do_nguyen_ly_6_o_rfid.pdf) ([PNG](docs/so_do_nguyen_ly_6_o_rfid.png)).

| Ô tắm | Công tắc giả lập radar | Công tắc giả lập lưu lượng |
|---|---|---|
| 1 | GPIO39 | GPIO40 |
| 2 | GPIO9 | GPIO10 |
| 3 | GPIO11 | GPIO12 |
| 4 | GPIO13 | GPIO8 |
| 5 | GPIO17 | GPIO18 |
| 6 | GPIO21 | GPIO47 |

| Đầu đọc RC522 (mỗi ô 1 cái) | Chân module | GPIO ESP32-S3 |
|---|---|---|
| Chung cho cả 6 | SCK / MOSI / MISO | 4 / 5 / 6 |
| Chung cho cả 6 | RST → 3V3, 3.3V → 3V3, GND → GND, IRQ bỏ trống | |
| SDA (SS) | Ô1 / Ô2 / Ô3 / Ô4 / Ô5 / Ô6 | 1 / 2 / 14 / 3 / 43 / 0 |

| Thiết bị | Chân module | GPIO ESP32-S3 |
|---|---|---|
| MAX98357A | LRC / BCLK / DIN | 16 / 15 / 7 |
| MAX98357A | GAIN → GND (12 dB), SD → VIN (5 V), VIN → 5 V, GND → GND | |
| OLED 0.91" SSD1306 128x32 (I2C 0x3C) | SDA / SCK | 41 / 42 (VCC 3.3 V) |

Không dùng: GPIO35-37 (PSRAM OPI), GPIO19/20 (USB nạp code), GPIO45 (chân strapping chọn điện áp flash), GPIO44 (nối chip USB-UART), GPIO48/38 (LED RGB onboard). GPIO0/3/43 dùng làm chân CS được vì chỉ là ngõ ra mức cao khi rảnh.
Sáu RC522 ăn khoảng 0,3 A ở 3V3 (ước tính): nên cấp 3V3 riêng (AMS1117 từ 5V), nối chung GND, dây SPI ngắn (≤ 30 cm).

- **Công tắc radar:** nhấn nhả, không giữ trạng thái: đang nhấn = có người, nhả = không có người (đổi `RADAR_BTN_TOGGLE true` nếu muốn mỗi lần nhấn đổi trạng thái).
- **Công tắc lưu lượng:** giữ = nước đang chảy; **số giây giữ = lượng nước**. Chỉ tính khi ô đó đang có người.
- Mặc định cần đạt 10 giây; giữ công tắc nước quá 2 giây khi không có người → loa đọc "Ô tắm số N. Bạn tắm chưa đạt, yêu cầu tắm lại" và xóa số giây đã tính. Đạt → "Ô tắm số N. Bạn đã tắm đạt yêu cầu". Nhiều ô cùng lúc thì loa đọc lần lượt. Không nước, không người 30 giây → ô kết thúc lượt.
- **Thông báo:** ô chuyển KHÔNG ĐẠT, hết lượt và quẹt thẻ cửa khu sạch được gửi về Hub để báo lên app. Cửa khu sạch ở bản demo được **mô phỏng**: lệnh Serial `cua <uid>` hoặc ô "Mô phỏng quẹt thẻ cửa khu sạch" trên trang Hub. Thẻ có lượt ĐẠT trong 15 phút (cài được) và chưa dùng thì được mở (loa "đã nhận thẻ"), ngược lại bị từ chối (loa "tắm chưa đạt"). Bản thật: bộ trung tâm S3 điều khiển chốt cửa (sơ đồ `so_do_s3_trung_tam_cua`).
- **Cài đặt mốc trên trang Hub** (tab Thiết bị → "Cài đặt mốc ô tắm", hiện khi chọn thiết bị chạy demo này): lượng nước cần đạt (1–500 s), ngưỡng xả nước khi không có người (0,5–60 s), thời gian không người + không nước để kết thúc lượt và reset ô (5–600 s), nhắc lại "tắm chưa đạt" (3–120 s), nhắc lại "quẹt thẻ" (3–120 s). Board lưu vào flash, giữ sau khi khởi động lại, và gửi giá trị đang dùng trong telemetry `cfg`.
- **OLED:** dòng 1 mức cần đạt và HUB khi đã nối server; 3 dòng sau mỗi dòng 2 ô, dạng `3*~ 6.4` (số ô, `*` có người, `~` nước chảy, số giây đã tính; `DAT`, `LOI` nhấp nháy khi không đạt, `--` khi chờ).
- LED RGB onboard: đỏ = có ô không đạt, tím = vừa có ô đạt, xanh dương = có ô đang tắm, xanh lá = có người, trắng nhạt = chờ.
- **Thẻ RFID:** người vào ô chạm thẻ (vòng tay Mifare/NTAG 13.56 MHz) vào đầu đọc của ô → loa đọc "Ô tắm số N. Đã nhận thẻ, mời bạn bắt đầu tắm". **Chưa quẹt thẻ thì nước không được tính**, loa nhắc "Vui lòng quẹt thẻ trước khi tắm" mỗi 8 giây. Người khác quẹt thẻ vào ô → chốt lượt của người trước. Ô không gắn đầu đọc thì chạy như cũ.
- **Lượt tắm:** hết lượt (30 giây không nước, không người), reset, hoặc có người khác quẹt thẻ → ESP32 gửi bản ghi (thẻ, ô, đạt / không đạt / chưa đạt, số giây, số lần vi phạm, giờ vào/ra) về Hub. Mất mạng thì giữ tối đa 20 bản ghi và gửi lại; server chống ghi trùng.
- **Tab "Lượt tắm" trên web:** tổng hợp theo người, danh sách lượt tắm lọc theo ngày / kết quả / tên hoặc mã thẻ, nút **Xuất Excel (CSV)**. Admin thấy thêm "Thẻ vừa quẹt" (quẹt thẻ mới rồi bấm *Gán tên*) và "Người dùng thẻ" (thêm, sửa, khóa, xóa).
- Thử không cần đầu đọc: gõ lệnh Serial `the 2 04A1B2C3` để giả lập quẹt thẻ ở ô 2.
- OLED: ô đã quẹt thẻ có dấu `#`; có người mà chưa quẹt thẻ thì nhấp nháy `THE?`.
- Web: dữ liệu từng ô hiện dạng "Ô 3 · Nước đã tính", "Ô 3 · Người tắm" (tên theo thẻ). Ô "Lượng nước cần đạt" dùng đơn vị giây cho bản này; "Reset lượt tắm" chọn được một ô hoặc tất cả.

### Giọng thông báo (demo 04 và 05)
Câu thông báo dùng giọng Google tiếng Việt, nhúng sẵn trong firmware (file gốc ở `firmware/tools/voice/`). Đổi câu:

    python3 firmware/tools/google_tts.py --fail "Bạn tắm chưa đạt, yêu cầu tắm lại"
    python3 firmware/build.py --demos 04_shower_control 05_shower_button

Script dùng dịch vụ đọc của Google Dịch (không chính thức, không cần key) và cần `ffmpeg`. Script cũng tạo câu "Ô tắm số một"… "số sáu", "Đã nhận thẻ…", "Vui lòng quẹt thẻ…" cho demo 05. Muốn dùng giọng tự thu thì đưa các file WAV vào `firmware/tools/wav2h.py`.

### Tự sửa / thêm demo hoặc thêm loại board
1. Cài `arduino-cli`, core `esp32:esp32`, thư viện `WebSockets` (Links2004), `ArduinoJson` v7 và `MFRC522` (miguelbalboa, cho demo 05), `pip install esptool`.
2. Sửa hoặc thêm thư mục trong `firmware/demos/<tên>/` gồm `<tên>.ino` và `demo.json`. Bảng phân vùng được script tự gắn từ `firmware/layouts/` (có sẵn phân vùng `hubcfg`).
3. Chạy `python3 firmware/build.py` (hoặc `--targets esp32c3 --demos 02_hub_basic` để dựng một phần). Script biên dịch, gộp ảnh flash đầy đủ và cập nhật `frontend/firmware/catalog.json`. Tải lại trang web là thấy firmware mới.
4. Thêm loại board mới: thêm một dòng vào `TARGETS` trong `build.py` (FQBN, chip, địa chỉ bootloader, bảng phân vùng).

Bản dựng sẵn được biên dịch với core ESP32 Arduino 2.0.9, WebSockets 2.7.3, ArduinoJson 7.4.2 và MFRC522 1.4.12.

## Giao thức JSON
ESP32 → server:
- `{"type":"hello","info":{"chip","chip_rev","cores","mac","flash_mb","psram_mb","ip","fw","fw_ver"}}`
- `{"type":"telemetry","data":{"temp":..,"rssi":..}}`
- `{"type":"ack","id":<id lệnh>,"ok":true}`
- `{"type":"event","kind":"stall_fail","stall":2,"uid":"04A1B2C3","nopres_s":2.3}` (ô vừa KHÔNG ĐẠT → thông báo)
- `{"type":"event","kind":"door","eid":"<mã duy nhất>","door":"sach","uid":"04A1B2C3","allowed":true,"reason":"..."}` (quẹt thẻ cửa khu sạch; server trả `{"type":"event_ack","eid"}`, gửi lại không bị trùng)
- `{"type":"event","kind":"card","stall":2,"uid":"04A1B2C3"}` (quẹt thẻ), `{"type":"event","kind":"shower_session","sid":..,"stall","uid","result","water_s","target_s","fails","duration_s","ended_ago_s"}` (lượt tắm; server trả `{"type":"event_ack","sid"}`)

Server → ESP32:
- `{"type":"command","id":12,"command":"relay","payload":{"on":true}}`

Lệnh cho phép (server kiểm tra tham số): `relay`, `rgb`, `interval`, `reboot`, `scan`, `shower_target`, `shower_reset`, `shower_config`, `shower_door`. Thêm lệnh mới ở `COMMANDS` trong `backend/server.js` và `hub.onCommand()` trong firmware.

## API REST
Cần đăng nhập (cookie phiên `POST /api/auth/login`). Phía ESP32 vẫn dùng `DEVICE_TOKEN`.
- `GET  /api/devices`, `GET /api/telemetry?device=...&limit=100`, `GET /api/commands?device=...`
- `POST /api/command` `{"device_id":"esp32s3-01","command":"relay","payload":{"on":true}}` (admin/operator)
- Lệnh và tham số hợp lệ: `relay {on:bool}`, `rgb {r,g,b: 0-255}`, `interval {ms: 500-600000}`, `reboot {}`, `scan {}`, `shower_target {liters: 1-500}`, `shower_reset {stall: 0-7}` (0 = mọi ô), `shower_config {target_s, nopres_s, session_end_s, fail_repeat_s, card_repeat_s, door_valid_s}` (giây, gửi mục nào đổi mục đó), `shower_door {uid}` (mô phỏng quẹt thẻ cửa khu sạch)
- Quản trị (admin): `/api/admin/users` (`sites: [id]`), `/api/admin/devices/:id` (`name`, `room_id`), `/api/admin/audit`, `POST/PATCH/DELETE /api/admin/sites[/:id]` `{name, address}`, `/api/admin/rooms[/:id]` `{site_id, area, name}`
- Site và thông báo: `GET /api/sites` (site → phòng → thiết bị, trạng thái, số liệu hôm nay), `GET /api/notifications?site&kind&before&limit`, `GET /api/shower/doors?site&from&to`, `GET /api/push/key`, `POST /api/push/subscribe|unsubscribe|test`, `PUT /api/me/notify {kinds: [stall_fail, session, door]}`
- Demo tắm: `GET /api/shower/sessions?site=..&from=YYYY-MM-DD&to=...&result=dat|khong_dat|chua_dat&q=...`, `GET /api/shower/sessions.csv` (cùng bộ lọc), `GET /api/shower/summary?from&to`, `GET /api/shower/people`; admin: `POST/PATCH/DELETE /api/shower/people[/:id]` `{card_uid, name, note, active}`, `GET /api/shower/taps`

Lệnh gửi khi ESP32 offline sẽ được lưu ở trạng thái `pending` và gửi lại khi thiết bị kết nối.
