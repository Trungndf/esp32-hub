# ESP32-S3 Hub

> **Bản test HTTPS** (sao từ PR 1, thêm bản sửa lỗi 403). Đang thử trên NAS Synology DSM 7, tên miền `synology.me`,
> HTTPS cổng ngoài 3333 qua Reverse Proxy của DSM (modem giữ cổng 80/443):
> - Reverse Proxy: nguồn HTTPS `tennas.synology.me:3333` → đích HTTP `localhost:8080` (bằng `WEB_PORT`).
> - Tiêu đề tùy chỉnh: *Tạo → WebSocket*, thêm `X-Forwarded-Proto` = `$scheme`. Gán chứng chỉ NAS cho mục `:3333`.
> - Modem chuyển cổng TCP 3333 về NAS. ESP32 ngoài mạng: server tên miền, cổng 3333, bật TLS.
> - Đã sửa: WebSocket `/ws/ui` bị 403 vì DSM bỏ `:3333` khỏi Host. Backend giờ chỉ so tên miền của Origin, bỏ qua cổng.
> - Đổi tên giao diện thành **Smart Shower Hub**.
> - Mới: tài khoản có **email** và **họ tên**. Ô đăng nhập nhận tên đăng nhập hoặc email; trang Hub và app hiện họ tên người dùng.

Web server Docker Compose kết nối 2 chiều với ESP32-S3 N16R8.

    ESP32 ⇄ WebSocket ⇄ nginx (frontend) ⇄ Node.js (backend) ⇄ PostgreSQL
    Trình duyệt ⇄ WebSocket ⇄ nginx ⇄ backend

## Chạy server
1. Sửa `.env`: mật khẩu DB, `DEVICE_TOKEN`, `JWT_SECRET` (`openssl rand -hex 32`), `ADMIN_USER`, `ADMIN_PASSWORD`, `WEB_PORT`.
2. `docker compose up -d --build`
3. Mở `http://<IP-máy>:8080` và đăng nhập bằng tài khoản admin.
   - Nếu để trống `ADMIN_PASSWORD`, mật khẩu tạm được in ra log lần khởi động đầu: `docker compose logs backend`.
   - Tài khoản admin chỉ được tạo khi bảng `users` còn trống. Đang chạy bản cũ thì cứ `docker compose up -d --build`, bảng mới tự được thêm, dữ liệu cũ giữ nguyên.

## Giao diện quản trị (trang chính)
Bố cục kiểu trang admin: menu bên trái (thu gọn thành nút ☰ trên điện thoại), thanh trên cùng có tên trang, trạng thái realtime và menu tài khoản (đổi mật khẩu, đăng xuất).
- **Bảng điều khiển:** số thiết bị online, lượt tắm hôm nay, tỷ lệ đạt, số lần vi phạm; bảng thiết bị (bấm để mở giám sát) và lượt tắm gần đây.
- **Vận hành:** Giám sát & điều khiển, Lượt tắm, Thẻ & người tắm (admin).
- **Quản trị (admin):** Site & phòng tắm, Tài khoản, Thiết bị, Nhật ký, Nạp firmware.
Mỗi trang có địa chỉ riêng (`/#dash`, `/#mon`, `/#shower`, `/#sites`...), tải lại trang vẫn ở đúng chỗ.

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
Mỗi tài khoản có tên đăng nhập, và có thể thêm **email** (không trùng giữa các tài khoản, không phân biệt hoa thường) cùng **họ tên**. Người dùng đăng nhập bằng tên đăng nhập hoặc email. Admin điền email, họ tên ở Quản trị → Tài khoản → Sửa. DB cũ được tự thêm 2 cột khi khởi động.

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

## Nạp firmware ngay trên web (menu "Nạp firmware", chỉ admin)
Hỗ trợ **ESP32, ESP32-S2, ESP32-S3 và ESP32-C3**. Trang tự nhận dạng chip, dung lượng flash và PSRAM, rồi chọn đúng bản dựng.

1. Cắm board vào máy đang mở trang web bằng cáp USB (có dữ liệu).
2. Mở menu **Nạp firmware** → *Chọn cổng và kết nối*. Trang hiện chip, flash, PSRAM, MAC.
3. Chọn nguồn firmware:
   - **Firmware demo có sẵn:** kiểm tra lại "Loại board" (tự chọn theo chip), chọn demo, điền WiFi, địa chỉ server, ID thiết bị, chân LED/relay.
   - **File .bin của bạn:** chọn một hoặc nhiều file. Trang tự đoán loại file (ảnh gộp, bootloader, partitions, app) từ nội dung và tên file rồi điền địa chỉ theo chip. Địa chỉ sửa được, phải chia hết cho 0x1000.
4. Bấm *Nạp firmware*. Ngoài ra có nút *Khởi động lại board* và *Xóa toàn bộ flash*.

WiFi, địa chỉ server, token, ID thiết bị được ghi vào phân vùng `hubcfg` trong flash khi nạp demo, nên **không cần sửa code hay biên dịch lại**. Board khởi động xong sẽ tự xuất hiện ở trang Giám sát & điều khiển, kèm loại chip và firmware.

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
| `04_shower_control` | Hệ thống tắm có kiểm soát (chỉ ESP32-S3): lưu lượng YF-S201 + radar RD-03 + loa I2S MAX98357A. Xem mục bên dưới |
| `05_shower_button` | Bản mô phỏng 6 ô tắm bằng công tắc + định danh người tắm bằng thẻ RFID RC522 (chỉ ESP32-S3 N16R8). Xem mục bên dưới |
| `06_shower_node_c3` | Node ESP32-C3 của hệ thống thật: một firmware cho **ô tắm** hoặc **lối vào zíc zắc**, liên lạc với bộ trung tâm S3 qua ESP-NOW, không dùng thẻ (lối vào: mỗi đầu zíc zắc 1 Omron E3JK-DR11 vừa đếm vừa điều khiển bơm phun: C1 đếm vào, C2 đếm ra, bơm chạy khi còn người trong zíc zắc). Xem mục "Hệ thống C3 + S3" |
| `07_shower_gateway_s3` | Bộ trung tâm ESP32-S3 N16R8 của một phòng tắm (không dùng thẻ): loa, OLED, chu kỳ nhóm cho 1 hoặc 2 cửa qua khu sạch (đếm người qua C1, chỉ mời qua khi mọi ô đạt, cửa không khóa, đếm người qua và báo người qua sớm), lưu sự kiện vào flash rồi gửi Hub |
| `08_office_speaker` | Loa thông báo văn phòng ESP32-S3 N16R8 + DAC PCM5102A + amply: đọc câu Hub soạn (giọng Google), hẹn giờ, đọc theo sự kiện khu tắm. Xem [docs/loa_van_phong.md](docs/loa_van_phong.md) |

Các demo dùng thư viện `firmware/libraries/HubClient` (WebSocket 2 chiều, tự kết nối lại, đọc cấu hình từ `hubcfg`, tự chọn LED theo chip).
File `.bin` dựng sẵn nằm ở `frontend/firmware/` cùng `catalog.json` (5 file: demo 04 x 2 loại ESP32-S3 + demo 05 và 07 cho N16R8 + demo 06 cho ESP32-C3). `demo.json` có thể giới hạn loại board bằng khóa `targets`.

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
- **Cài đặt mốc trên trang Hub** (trang Giám sát & điều khiển → "Cài đặt mốc ô tắm", hiện khi chọn thiết bị chạy demo này): lượng nước cần đạt (1–500 s), ngưỡng xả nước khi không có người (0,5–60 s), thời gian không người + không nước để kết thúc lượt và reset ô (5–600 s), nhắc lại "tắm chưa đạt" (3–120 s), nhắc lại "quẹt thẻ" (3–120 s). Board lưu vào flash, giữ sau khi khởi động lại, và gửi giá trị đang dùng trong telemetry `cfg`.
- **OLED:** dòng 1 mức cần đạt và HUB khi đã nối server; 3 dòng sau mỗi dòng 2 ô, dạng `3*~ 6.4` (số ô, `*` có người, `~` nước chảy, số giây đã tính; `DAT`, `LOI` nhấp nháy khi không đạt, `--` khi chờ).
- LED RGB onboard: đỏ = có ô không đạt, tím = vừa có ô đạt, xanh dương = có ô đang tắm, xanh lá = có người, trắng nhạt = chờ.
- **Thẻ RFID:** người vào ô chạm thẻ (vòng tay Mifare/NTAG 13.56 MHz) vào đầu đọc của ô → loa đọc "Ô tắm số N. Đã nhận thẻ, mời bạn bắt đầu tắm". **Chưa quẹt thẻ thì nước không được tính**, loa nhắc "Vui lòng quẹt thẻ trước khi tắm" mỗi 8 giây. Người khác quẹt thẻ vào ô → chốt lượt của người trước. Ô không gắn đầu đọc thì chạy như cũ.
- **Lượt tắm:** hết lượt (30 giây không nước, không người), reset, hoặc có người khác quẹt thẻ → ESP32 gửi bản ghi (thẻ, ô, đạt / không đạt / chưa đạt, số giây, số lần vi phạm, giờ vào/ra) về Hub. Mất mạng thì giữ tối đa 20 bản ghi và gửi lại; server chống ghi trùng.
- **Tab "Lượt tắm" trên web:** tổng hợp theo người, danh sách lượt tắm lọc theo ngày / kết quả / tên hoặc mã thẻ, nút **Xuất Excel (CSV)**. Admin thấy thêm "Thẻ vừa quẹt" (quẹt thẻ mới rồi bấm *Gán tên*) và "Người dùng thẻ" (thêm, sửa, khóa, xóa).
- Thử không cần đầu đọc: gõ lệnh Serial `the 2 04A1B2C3` để giả lập quẹt thẻ ở ô 2.
- OLED: ô đã quẹt thẻ có dấu `#`; có người mà chưa quẹt thẻ thì nhấp nháy `THE?`.
- Web: dữ liệu từng ô hiện dạng "Ô 3 · Nước đã tính", "Ô 3 · Người tắm" (tên theo thẻ). Ô "Lượng nước cần đạt" dùng đơn vị giây cho bản này; "Reset lượt tắm" chọn được một ô hoặc tất cả.

### Hệ thống C3 + S3 theo chu kỳ nhóm, không dùng thẻ (`06_shower_node_c3` + `07_shower_gateway_s3`)
Mỗi phòng tắm có **một bộ trung tâm ESP32-S3** (nối WiFi, gửi Hub, loa thông báo ở cửa qua khu sạch), **mỗi ô tắm một ESP32-C3 SuperMini** và **một ESP32-C3 ở lối vào zíc zắc** (không cần WiFi). C3 nói chuyện với S3 bằng ESP-NOW trên kênh WiFi của router. Từ bản 2.0 không còn thẻ RFID; bản 2.1 bỏ trạm phun xà phòng và khóa cửa, chạy theo "Nguyên lý vận hành nhà tắm thông minh theo thiết kế tập thể" (sơ đồ: [docs/so_do_chu_ky_nhom.pdf](docs/so_do_chu_ky_nhom.pdf)):

- **Lối vào zíc zắc** (thay trạm xà phòng): người đi một hàng qua đường zíc zắc có vòi phun sát trùng.
- Mỗi đầu zíc zắc chỉ **một** cảm biến Omron **E3JK-DR11**, vừa đếm vừa điều khiển bơm (bản 2.3).
- **C1** ở đầu zíc zắc: tia bị che thì **bơm phun bật ngay**; người đi qua hết (tia hết che) thì S3 đếm thêm 1 người vào.
- **C2** ở **cuối zíc zắc**: đếm người ra khỏi zíc zắc (người đã qua C1 trong `walk_s` giây, mặc định 20 s, tối thiểu 1,5 s). **Bơm chạy suốt khi còn người trong zíc zắc**; người cuối ra C2 thì bơm chạy thêm `spray_s` (mặc định 5 s) rồi tắt. Ai qua C1 mà quá `walk_s` không thấy ra ở C2 thì thôi tính. C2 thấy người khi zíc zắc **đang trống** = người đi **ngược** từ trong ra: **ngắt bơm ngay**, C1 không đếm, không bật bơm trong 5 s. Tắt C2 trong 2 khung giờ vào ca (mặc định 06:30–07:30 và 13:30–14:15); lúc đó bơm chạy theo C1 và tắt sau `walk_s`.
- **Cửa qua khu sạch** (trước đây gọi T1): sau ô tắm cuối, **không khóa**. S3 chỉ thông báo bằng loa (thêm đèn xanh/đỏ nếu lắp) và đếm người qua bằng cảm biến (tùy chọn).

**Một chu kỳ nhóm (mỗi cửa một chu kỳ riêng; 2 cửa Nam/Nữ thì ô và lối vào nhóm 2 thuộc cửa 2):**
1. Người đầu tiên qua C1: bắt đầu chu kỳ, bắt đầu đếm ngược (mặc định 7 phút).
2. Mỗi người tiếp theo qua C1: đếm thêm 1, đếm ngược tính lại từ đầu. Cách người trước quá 2 phút thì ghi "vào muộn" (vẫn đếm).
3. Ô tắm không cần thẻ, không dùng van (chỉ radar + cảm biến lưu lượng): nước chỉ được tính khi radar thấy người. Đủ 20 L → ĐẠT. Xả nước khi vắng người quá 5 s → KHÔNG ĐẠT, tắm lại từ đầu.
4. Hết đếm ngược, **loa chỉ mời qua khu sạch khi đủ cả ba điều kiện:** không còn ô nào lỗi (KHÔNG ĐẠT hoặc bỏ dở chưa đủ nước), không còn ô đang tắm dở, và số lượt ĐẠT ≥ số người C1 đã đếm (tắt được). Ví dụ 5 ô, 1 ô không đạt → chưa mời qua tới khi ô đó tắm lại và đạt; ô lỗi bắt đầu tắm lại thì đếm ngược tính lại từ lúc đó.
5. Thiếu điều kiện: loa ("Còn ô tắm chưa đạt, chưa được qua khu sạch…" hoặc "Số lượt tắm đạt chưa đủ…") mỗi 30 s, đèn đỏ, app nhận thông báo loại **Cửa**.
6. Đủ điều kiện: loa "Cả nhóm đã tắm đạt, mời qua khu sạch", đèn xanh. Cảm biến ở cửa đếm người qua; qua đủ số người vào (hoặc hết 5 phút) → loa "Nhóm trước đã qua khu sạch, mời nhóm tiếp theo vào", bản ghi chu kỳ lên Hub. Người qua C1 lúc này → bắt đầu chu kỳ mới, không cộng dồn.
7. **Có người qua cửa khu sạch khi chưa được mời** (cửa không khóa): loa "Chưa được qua khu sạch, vui lòng quay lại ô tắm", đèn đỏ, app nhận thông báo, chu kỳ ghi số lần qua sớm.
8. Có người tắm ở ô mà C1 không đếm được → S3 vẫn mở chu kỳ (ghi "không qua C1") và chỉ mời qua khi ô đó đạt.

Trên trang Hub (Giám sát & điều khiển, chọn bộ trung tâm S3), khung **Chu kỳ nhóm – cửa qua khu sạch** hiện từng cửa: thời gian còn lại, số vào / đạt / không đạt / qua khu sạch, ô đang lỗi, số lần qua sớm, lý do chưa cho qua; nút **Cho qua cưỡng bức** (loa mời qua, ghi nhật ký người bấm, app nhận thông báo), **Xóa lỗi ô** (khi cảm biến ô hỏng), **Hủy chu kỳ**, và **+1 người vào / +1 người qua** để thử khi chưa lắp cảm biến. Bên dưới là **Lịch sử chu kỳ**. Mọi mốc (đếm ngược, khoảng cách 2 người, điều kiện đủ lượt, có cảm biến đếm, thời gian chờ qua tối đa, thời gian bơm, thời gian đi hết zíc zắc, C2 và 2 khung giờ tắt C2, múi giờ) nằm trong "Cài đặt mốc ô tắm". Nút **Chạy thử bơm phun 5 giây** để mồi bơm.

| Tình huống | Hệ thống làm gì |
|---|---|
| Một ô KHÔNG ĐẠT hoặc bỏ dở | Chưa mời qua khu sạch tới khi ô đó tắm lại và đạt; loa nhắc mỗi 30 s, đèn đỏ, app nhận thông báo |
| Số lượt đạt ít hơn số người vào (có người không vào ô tắm) | Chưa mời qua, loa + app. Người quản lý kiểm tra rồi cho qua cưỡng bức nếu cần |
| Có người qua cửa khu sạch khi chưa được mời | Loa nhắc quay lại, đèn đỏ, app nhận thông báo, ghi vào lịch sử chu kỳ (cần cảm biến đếm ở cửa) |
| Người đi ngược ra lối vào | C2 cuối zíc zắc báo → ngắt bơm ngay, C1 không đếm, không bật bơm trong 5 s (ngoài 2 khung giờ vào ca) |
| Bình dung dịch sát trùng sắp hết (phao, tùy chọn) | Không bật bơm (bảo vệ bơm) nhưng vẫn đếm người, loa nhắc, app nhận thông báo |
| Node mất tín hiệu quá 1 phút | App nhận thông báo loại **Thiết bị**. Ô lỗi vẫn chặn mời qua; dùng "Xóa lỗi ô" nếu ô hỏng |
| Cảm biến của ô hỏng (bản 2.3) | Đèn đỏ ở ô chớp mã: **4 nhanh 2 chậm** = lỗi cảm biến lưu lượng (có người liên tục `flow_err_s` giây, mặc định 120, mà không có xung; hoặc đọc > 40 L/phút), **2 nhanh 3 chậm** = lỗi radar (RD-03 không trả lời UART 2 lần hỏi liên tiếp, hỏi mỗi 20 s khi ô trống). App nhận thông báo loại **Thiết bị**, hết lỗi tự tắt |
| C3 mất kết nối với S3 | Đèn đỏ ở ô (và ở lối vào) chớp **3 nhanh 1 chậm**; ô vẫn tính đạt/không đạt, gửi lại khi có kết nối. Nhiều lỗi cùng lúc thì chớp lần lượt từng mã |
| Mất mạng Hub | S3 vẫn chạy chu kỳ, ghi sự kiện vào flash (tối đa 2000), có mạng thì gửi lần lượt |

**Chân C3 SuperMini** (`node_config.h`; tránh GPIO2/8/9, 18/19):

| Thiết bị | Ô tắm | Lối vào zíc zắc |
|---|---|---|
| Radar RD-03 OT1 (ô tắm) / **C1 Omron E3JK-DR11** qua opto PC817 | GPIO3 | GPIO3 |
| **C2** cuối zíc zắc, đếm người ra (E3JK qua PC817; chạm GND = có người) | – | GPIO4 |
| RD-03 TX → C3 / C3 → RD-03 RX (UART cài radar) | GPIO20 / GPIO5 | – |
| YF-S201 dây vàng qua chia áp 10k/20k | GPIO1 | – |
| MOSFET hoặc relay **bơm phun** (ô tắm không dùng van từ bản 2.2) | – | GPIO0 |
| **Đèn LED xanh** (qua 330 Ω, sáng liên tục khi lượt tắm ĐẠT) | GPIO6 | – |
| **Đèn LED đỏ** (qua 330 Ω, chớp mã lỗi; lối vào chỉ báo mất kết nối) | GPIO7 | GPIO7 (tùy chọn) |
| Phao báo mức bình dung dịch (tùy chọn, nối GND, pull-up nội) | – | GPIO21 |

**Đấu Omron E3JK-DR11** (phản xạ khuếch tán, tầm 2,5 m, nguồn 24–240 V AC/DC, ngõ ra relay SPDT 3 tiếp điểm Ta/Tb/Tc): cấp nguồn riêng cho cảm biến (dây nâu/xanh, 24 V DC hoặc 220 V AC), **không nối dây nguồn của cảm biến vào mạch C3**. Relay của E3JK cần dòng tối thiểu **10 mA ở 5 V**, nên **không nối tiếp điểm thẳng vào GPIO**: đấu qua opto **PC817** như sơ đồ: +5V → 330 Ω → PC817 chân 1, chân 2 → Tb (thường mở, dây đỏ); Tc (chân chung, dây đen) → GND; PC817 chân 4 → GPIO (kéo lên 3V3 qua 10 k, tụ 100 nF xuống GND), chân 3 → GND. Ta (thường đóng, dây trắng) để trống. Màu dây theo bảng của nhà phân phối, cần đối chiếu nhãn cáp. Đặt công tắc **Light-ON**, dùng đồng hồ xác nhận Tb đóng với Tc khi có người (có người = GPIO mức THẤP, mặc định của firmware lối vào; ngược lại gõ `c1muc 1` hoặc chọn "mức CAO" trên Hub). Lắp C1 ngang hông người (~1 m), chiếu ngang lối đi, chỉnh núm độ nhạy để không bắt tường đối diện. C2 cùng loại đặt ở cuối đường zíc zắc. Cảm biến đếm người qua cửa khu sạch trên S3 đấu giống hệt.

**Sơ đồ nguyên lý đấu nối từng mạch (bản 2.3):** [docs/so_do_dau_noi/so_do_dau_noi_2_3.pdf](docs/so_do_dau_noi/so_do_dau_noi_2_3.pdf) (3 trang A3: C3 ô tắm, C3 lối vào zíc zắc, S3 trung tâm + cửa qua khu sạch).

**Chân S3 N16R8** (`gateway_config.h`): loa MAX98357A BCLK15 LRC16 DIN7, OLED SDA41 SCL42; **cảm biến đếm người qua cửa khu sạch** cửa 1 GPIO10, cửa 2 GPIO14 (E3JK qua opto PC817 như trên, hoặc tia hồng ngoại NPN; chạm GND = có người; 2 lần cắt tia cách nhau dưới 0,5 s tính là 1 người; không lắp thì đặt "Có cảm biến đếm người qua cửa khu sạch" = 0); đèn xanh GPIO39, đỏ GPIO40 (tùy chọn). Bản 2.1 không còn relay khóa, công tắc cửa, nút mở và còi.

**Cài đặt lần đầu** (Serial Monitor 115200, mỗi lệnh lưu flash rồi tự khởi động lại):
1. Nạp `07_shower_gateway_s3` cho S3 trên trang "Nạp firmware" (nhập WiFi + server như thường). Gõ `khoa <khóa phòng 8-63 ký tự>`, `phong <số phòng>`, nếu có 2 cửa (Nam/Nữ) thì `socua 2`.
2. Nạp `06_shower_node_c3` cho từng C3 (không cần WiFi). Gõ `khoa <đúng khóa phòng>`, `phong <số phòng>`, `so <số ô 1-30>`. Lối vào: `vaitro loivao` và `so <số lối vào, vd 10>`. Hai cửa: ô và lối vào thuộc khu Nữ gõ `nhom 2`. Radar mức thấp khi có người: `radar 0`; C1 lối vào mức cao khi có người: `c1muc 1`; phao ngược: `muc 0`; cảm biến lưu lượng khác YF-S201: `xung <số xung/lít>`. Các mục số node, nhóm, mức radar/C1, phao, xung/lít cũng cài được trên trang Hub (khung "Cài node C3") khi node đang online; khóa phòng, số phòng và vai trò chỉ cài qua Serial.
3. C3 tự dò kênh và kết nối S3 (LED nháy nhanh = chưa kết nối). Gõ `status` trên S3 để xem danh sách node và chu kỳ.
4. Gán S3 vào phòng trên trang Hub, chỉnh các mốc ở "Cài đặt mốc ô tắm"; S3 tự gửi xuống các C3.
5. Bản 2.1 đổi giao thức ESP-NOW (ShowerLink VER 5): phải nạp lại **cả C3 lẫn S3**.

**Radar RD-03 của ô tắm nối đủ chân** (5 dây: 3V3, GND, OT1→GPIO3, TX→GPIO20, RX←GPIO5). OT1 vẫn báo có người như cũ; UART dùng để cài radar. Nếu chỉ nối OT1, node vẫn chạy và mục radar trên Hub bị ẩn. Cài trên trang Hub, khung "Cài node C3", dòng **Radar RD-03** (hoặc Serial trên C3):
- **Khoảng cách** "Bắt từ … đến …": radar chia 16 cổng, mỗi cổng 0,7 m (cổng n phủ n×0,7 đến (n+1)×0,7 m). Ô tắm 1×1 m đặt radar trên tường thường chọn 0–1,4 m để không bắt người ở ô bên cạnh / lối đi. Serial: `rdgan <0-15>`, `rdxa <0-15>`.
- **Độ nhạy** 1–10 (5 = ngưỡng gốc; mỗi nấc ±1,5 dB). Bắt nhầm khi ô trống thì giảm, người đứng yên bị mất thì tăng. Serial: `rdnhay <1-10>`.
- **Giữ "có người"** (giây) sau khi mất mục tiêu: nên 1–3 s, vì thời gian xả nước khi vắng người được tính sau mốc này. Serial: `rdgiu <giây>`.
- **Hiệu chỉnh nền** (`rdhieuchinh`): radar tự đo nhiễu môi trường 30–60 s rồi đặt ngưỡng từng cổng. Làm khi ô TRỐNG và nên mở nước như lúc tắm để radar học nhiễu tia nước. Ngưỡng sau hiệu chỉnh thành mốc gốc cho độ nhạy. **Về ngưỡng xuất xưởng** (`rdgoc`) bỏ kết quả hiệu chỉnh.
- Trang Hub hiện khoảng cách mục tiêu đang thấy và tiến độ hiệu chỉnh. Xem trên Serial: `rd`. Cài đặt lưu trong flash C3 và ghi lại xuống radar mỗi lần khởi động (thay radar cũng tự nhận cài đặt cũ).

Thử không cần cảm biến (gõ trên C3): ô tắm `gia nguoi 1`, `gia nuoc 12` (L/phút); lối vào `gia c1 1` rồi `gia c1 0` (1 người đi qua C1), `gia c2 1`, `gia muc 1`; `gia tat` để trả về cảm biến thật. Trên S3: `c1 [1|2]` (1 người qua C1), `ra [1|2]` (1 người qua cửa khu sạch), `moc [1|2]` (cho qua cưỡng bức), `play 3`.

**Bảo mật đường ESP-NOW:** mỗi gói có mã HMAC-SHA256 theo khóa phòng (gói giả hoặc của phòng khác bị bỏ), chống phát lại bằng nonce phiên do S3 cấp + số thứ tự. Phải đổi khóa mặc định (OLED/Serial nhắc). Mã nguồn giao thức: `firmware/libraries/ShowerLink`.

Giọng loa trung tâm (30 câu "Ô tắm số N" và các câu lối vào / chu kỳ nhóm / cửa qua khu sạch) nén IMA-ADPCM (~570 KB). Đổi câu: sửa `PHRASES` trong `firmware/tools/google_tts_gateway.py`, chạy script rồi `python3 firmware/build.py --demos 07_shower_gateway_s3`.

### Loa thông báo văn phòng (`08_office_speaker`)
Module chỉ để phát loa, nối WiFi thẳng lên Hub (không qua ESP-NOW). Trang Hub **Loa văn phòng**:
- **Phát ngay**: gõ chữ, Hub tạo giọng Google tiếng Việt (cần Hub ra được Internet tới `translate.googleapis.com`), nén IMA-ADPCM 24 kHz, loa tải về rồi đọc. Chọn loa, số lần đọc, chuông "tinh tong". Có nút Thử loa và Dừng phát.
- **Thư viện câu**: lưu câu hay dùng, nghe thử ngay trên trình duyệt.
- **Hẹn giờ**: giờ HH:MM + ngày trong tuần (theo `TZ` của container backend).
- **Đọc theo sự kiện khu tắm**: ô không đạt, hết giờ nhưng nhóm chưa được qua khu sạch (ô lỗi / thiếu lượt đạt), có người qua khu sạch khi chưa được phép, cửa mở quá lâu (bản có khóa), bình sát trùng lối vào sắp hết, node mất kết nối. Mỗi sự kiện bật/tắt và sửa câu được (biến `{o}`, `{cua}`, `{tram}`, `{node}`, `{phong}`, `{khu}`, `{site}`, `{lydo}`). Loa gắn vào một site chỉ đọc sự kiện của site đó; loa chưa gắn phòng đọc mọi sự kiện.
- **Cài đặt**: âm lượng (gửi xuống loa, lưu flash), chuông, giờ im lặng (lịch và sự kiện không phát; phát tay vẫn được), chống đọc lặp cùng câu.

Loa lưu đệm câu đã tải trong flash (~10 MB), câu lặp lại không phải tải lại. Lệnh phát không tới được loa trong 2 phút thì bỏ (không đọc muộn). Đấu nối (1 loa nén 20 W, amply mono) cho văn phòng 400 m²: [docs/loa_van_phong.md](docs/loa_van_phong.md). Serial: `trangthai`, `vol 0-100`, `thu`, `xoadem`.

### Giọng thông báo (demo 04 và 05)
Câu thông báo dùng giọng Google tiếng Việt, nhúng sẵn trong firmware (file gốc ở `firmware/tools/voice/`). Đổi câu:

    python3 firmware/tools/google_tts.py --fail "Bạn tắm chưa đạt, yêu cầu tắm lại"
    python3 firmware/build.py --demos 04_shower_control 05_shower_button

Script dùng dịch vụ đọc của Google Dịch (không chính thức, không cần key) và cần `ffmpeg`. Script cũng tạo câu "Ô tắm số một"… "số sáu", "Đã nhận thẻ…", "Vui lòng quẹt thẻ…" cho demo 05. Muốn dùng giọng tự thu thì đưa các file WAV vào `firmware/tools/wav2h.py`.

### Tự sửa / thêm demo hoặc thêm loại board
1. Cài `arduino-cli`, core `esp32:esp32`, thư viện `WebSockets` (Links2004), `ArduinoJson` v7 và `MFRC522` (miguelbalboa, cho demo 05), `pip install esptool`.
2. Sửa hoặc thêm thư mục trong `firmware/demos/<tên>/` gồm `<tên>.ino` và `demo.json`. Bảng phân vùng được script tự gắn từ `firmware/layouts/` (có sẵn phân vùng `hubcfg`).
3. Chạy `python3 firmware/build.py` (hoặc `--targets esp32c3 --demos 06_shower_node_c3` để dựng một phần). Script biên dịch, gộp ảnh flash đầy đủ và cập nhật `frontend/firmware/catalog.json`. Tải lại trang web là thấy firmware mới.
4. Thêm loại board mới: thêm một dòng vào `TARGETS` trong `build.py` (FQBN, chip, địa chỉ bootloader, bảng phân vùng).

Bản dựng sẵn được biên dịch với core ESP32 Arduino 2.0.9, WebSockets 2.7.3, ArduinoJson 7.4.2 và MFRC522 1.4.12.

## Giao thức JSON
ESP32 → server:
- `{"type":"hello","info":{"chip","chip_rev","cores","mac","flash_mb","psram_mb","ip","fw","fw_ver"}}`
- `{"type":"telemetry","data":{"temp":..,"rssi":..}}`
- `{"type":"ack","id":<id lệnh>,"ok":true}`
- `{"type":"event","kind":"stall_fail","stall":2,"uid":"04A1B2C3","nopres_s":2.3}` (ô vừa KHÔNG ĐẠT → thông báo)
- `{"type":"event","kind":"door","eid":"<mã duy nhất>","door":"sach","uid":"04A1B2C3","allowed":true,"reason":"..."}` (quẹt thẻ cửa khu sạch; server trả `{"type":"event_ack","eid"}`, gửi lại không bị trùng)
- `{"type":"event","kind":"card","stall":2,"uid":"04A1B2C3"}` (quẹt thẻ), `{"type":"event","kind":"shower_session","sid":..,"stall","uid","result","water_s","target_s","fails","duration_s","ended_ago_s"}` (lượt tắm; server trả `{"type":"event_ack","sid"}`). Bộ trung tâm S3 gửi `water_l`, `target_l` (lít), `soap` (`ok`/`none`/`waived`/`unknown`), `group` thay cho `water_s`.
- Bộ trung tâm S3 bản không thẻ: `group_cycle {door, in, out, passes, fails, late, no_c1?, forced, released, wait_s, duration_s, stalls_fail?, end: ra_du|het_gio|nhom_moi|huy}` (kết thúc chu kỳ nhóm, lưu bảng `group_cycles`, xem `GET /api/shower/cycles?device=`), `group_alarm {door, reason: o_loi|thieu_luot, in, passes, stalls?}` (hết giờ nhưng chưa cho qua → thông báo app + loa văn phòng), `group_early {door, in, passes, reason, stalls?}` (có người qua khu sạch khi chưa được mời → thông báo app + loa văn phòng); `group_cycle` có thêm `early?` (số lần qua sớm, cột `early`)
- Bộ trung tâm S3 (luôn có `eid`, server trả `event_ack` và bỏ trùng): `soap {station, uid, ok, sprayed_s}` (lưu lịch sử phun), `soap_skip {stall, uid}`, `soap_low {station, low}`, `door_alarm {door, open_s}`, `node_link {node, role, online}`, `stall_fail` có `eid`, `door` có `door: "sach2"` cho cửa 2.

Server → ESP32:
- `{"type":"command","id":12,"command":"door_open","payload":{"door":1}}`

Lệnh cho phép (server kiểm tra tham số): `rgb`, `interval`, `reboot`, `shower_target`, `shower_reset`, `shower_config`, `shower_door`, `door_open`, `door_mode`, `soap_prime`, `node_setup`, `group_release`, `group_clear`, `group_reset`, `group_sim`. Thêm lệnh mới ở `COMMANDS` trong `backend/server.js` và `hub.onCommand()` trong firmware.

## API REST
Cần đăng nhập (cookie phiên `POST /api/auth/login`). Phía ESP32 vẫn dùng `DEVICE_TOKEN`.
- `GET  /api/devices`, `GET /api/telemetry?device=...&limit=100`, `GET /api/commands?device=...`
- `POST /api/command` `{"device_id":"esp32s3-01","command":"door_open","payload":{"door":1}}` (admin/operator)
- Lệnh và tham số hợp lệ: `rgb {r,g,b: 0-255}`, `interval {ms: 500-600000}`, `reboot {}`, `shower_target {liters: 1-500}`, `shower_reset {stall: 0-30}` (0 = mọi ô), `shower_config {target_s, nopres_s, session_end_s, fail_repeat_s, card_repeat_s, door_valid_s}` (giây, gửi mục nào đổi mục đó; bộ trung tâm S3 thêm `target_l` 1-200, `valve_mode` 0/1, `offline_accept` 0/1, `door_open_s` 1-30, `door_alarm_s` 0-600, `soap_required` 0/1, `soap_valid_s` 60-7200, `spray_s` 3-60, `soap_min_s` 1-60, `soap_arm_s` 5-120, `volume` 10-100), `shower_door {uid, door?: 1|2}` (mô phỏng quẹt thẻ cửa khu sạch), `door_open {door}`, `door_mode {door, mode: auto|open|locked}`, `soap_prime {station: 0 = mọi trạm, s: 1-30}`, `node_setup {node: 1-30, new_node?: 1-30, group?: 1|2, radar_high?: bool, level_gnd_low?: bool, pulses_per_l?: 50-5000}` (cài phần cứng node C3 qua bộ trung tâm S3; node phải đang online, đổi số/nhóm thì node khởi động lại); bản không thẻ (S3 2.0) thêm vào `shower_config`: `spray_s` 3-120 và `walk_s` 3-120 (lối vào zíc zắc, S3 2.1), `flow_err_s` 0-255 (giây, ô tắm báo lỗi cảm biến lưu lượng, 0 = tắt, S3 2.2), `grp_countdown_s` 10-3600, `grp_gap_s` 10-1800, `grp_need_pass` 0/1, `grp_out_count` 0/1, `grp_release_s` 10-3600, `c2_enabled` 0/1, `c2_hold_s` 1-60, `c2_off1_from/to`, `c2_off2_from/to` (giờ phút HHMM, vd 630 = 06:30), `utc_offset_h` -12..14; lệnh chu kỳ nhóm `group_release {door}` (cho qua cưỡng bức), `group_clear {door, stall: 0-30}` (xóa lỗi ô, 0 = mọi ô), `group_reset {door}` (hủy chu kỳ), `group_sim {door, sensor: c1|out}` (giả lập 1 người vào / qua cửa khu sạch)
- Quản trị (admin): `/api/admin/users` (`sites: [id]`), `/api/admin/devices/:id` (`name`, `room_id`), `/api/admin/audit`, `POST/PATCH/DELETE /api/admin/sites[/:id]` `{name, address}`, `/api/admin/rooms[/:id]` `{site_id, area, name}`
- Site và thông báo: `GET /api/sites` (site → phòng → thiết bị, trạng thái, số liệu hôm nay), `GET /api/notifications?site&kind&before&limit`, `GET /api/shower/doors?site&from&to`, `GET /api/push/key`, `POST /api/push/subscribe|unsubscribe|test`, `PUT /api/me/notify {kinds: [stall_fail, session, door, soap, device]}`, `GET /api/shower/soaps?site&from&to` (lịch sử phun xà phòng)
- Loa văn phòng: `GET /api/speaker` (cài đặt, loa, thư viện, lịch, quy tắc, lịch sử); admin/operator: `POST /api/speaker/play {text | clip_id, devices?, chime?, repeat?: 1-3}`, `POST /api/speaker/stop|test`, `POST/DELETE /api/speaker/clips[/:id] {title, text}`, `GET /api/speaker/clips/:id/audio.wav`, `PUT /api/speaker/settings {volume, chime, dedupe_s, quiet: {enabled, from, to}}`, `POST/PUT/DELETE /api/speaker/schedules[/:id] {clip_id, at: "HH:MM", days: bit 0 = CN ... bit 6 = T7, repeat, enabled}`, `PUT /api/speaker/rules/:event {enabled, template, repeat}`. Loa tải âm thanh ở `GET /api/speaker/clip/<sha>?id=&token=` (DEVICE_TOKEN). Lệnh thiết bị: `spk_play` (chỉ Hub gửi), `spk_stop`, `spk_test`, `spk_config {volume 0-100, chime, amp_warm_ms 0-3000, amp_hold_s 0-600}`
- Demo tắm: `GET /api/shower/sessions?site=..&from=YYYY-MM-DD&to=...&result=dat|khong_dat|chua_dat&q=...`, `GET /api/shower/sessions.csv` (cùng bộ lọc), `GET /api/shower/summary?from&to`, `GET /api/shower/people`; admin: `POST/PATCH/DELETE /api/shower/people[/:id]` `{card_uid, name, note, active}`, `GET /api/shower/taps`

Lệnh gửi khi ESP32 offline sẽ được lưu ở trạng thái `pending` và gửi lại khi thiết bị kết nối.
