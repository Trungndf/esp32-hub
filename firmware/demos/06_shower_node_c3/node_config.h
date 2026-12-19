// Node ESP32-C3 SuperMini của hệ thống tắm: một firmware cho cả 2 vai trò
//   - "o"      : ô tắm (chỉ radar RD-03 + cảm biến lưu lượng YF-S201; đèn xanh báo đạt, đèn đỏ chớp mã lỗi)
//   - "loivao" : lối vào zíc zắc: mỗi đầu MỘT cảm biến Omron E3JK-DR11 vừa đếm vừa điều khiển bơm phun:
//                C1 (đầu) đếm người vào + bật bơm, C2 (cuối) đếm người ra; bơm chạy khi còn người trong
//                zíc zắc. C2 thấy người khi zíc zắc trống = người đi ngược => ngắt bơm. Phao bình (tùy chọn).
// Không dùng thẻ RFID: S3 tính chu kỳ nhóm và đọc loa ở cửa qua khu sạch.
// Vai trò, số node, số phòng, khóa phòng... cài qua Serial (115200) và lưu trong flash, xem README.
// KHÔNG dùng GPIO2/8/9 (chân strapping, GPIO8 là LED onboard), GPIO18/19 (USB nạp code).
#pragma once
#include <Arduino.h>

// ---- Ô tắm ----
#define PIN_RADAR    3    // RD-03 chân OT1 (mặc định mức CAO = có người, đổi bằng lệnh "radar 0")
#define PIN_FLOW     1    // YF-S201 dây vàng qua cầu chia áp 10k/20k (5V -> 3,3V)
#define PIN_LED_OK   6    // đèn LED XANH: sáng liên tục khi lượt tắm ĐẠT (mức CAO = sáng, qua 330 ohm hoặc MOSFET cho đèn 12V)
#define PIN_LED_ERR  7    // đèn LED ĐỎ: chớp mã lỗi (mức CAO = sáng)
//   3 nhanh + 1 chậm = mất kết nối C3 - S3 | 4 nhanh + 2 chậm = lỗi cảm biến lưu lượng | 2 nhanh + 3 chậm = lỗi radar
//   Nhiều lỗi cùng lúc: lần lượt chớp từng mã. Không có lỗi: tắt.
#define BLINK_FAST_ON_MS   200
#define BLINK_FAST_OFF_MS  200
#define BLINK_SLOW_ON_MS   800
#define BLINK_SLOW_OFF_MS  400
#define BLINK_GAP_MS      1600    // nghỉ giữa 2 lần lặp mã

// ---- Lối vào zíc zắc ----
// Omron E3JK-DR11: phản xạ khuếch tán 2,5 m, nguồn 24-240 V AC/DC, ngõ ra RELAY SPDT (Ta/Tb/Tc).
// Relay cần tối thiểu 10 mA / 5 V => đấu qua opto PC817: +5V -330R- PC817(1), PC817(2) - Tb (NO, đỏ), Tc (COM, đen) - GND;
// PC817(4) -> GPIO (10k lên 3V3 + 100 nF xuống GND), PC817(3) -> GND. Light-ON: có người = mức THẤP.
// KHÔNG nối dây nguồn của cảm biến vào mạch C3. Sơ đồ: docs/so_do_dau_noi/so_do_dau_noi_2_3.pdf
#define PIN_C1            3   // C1 đầu zíc zắc: bị che => bật bơm, đi qua => đếm vào (mặc định chạm GND = có người, đổi bằng "c1muc 1")
#define PIN_C2            4   // C2 cuối zíc zắc: đếm người ra khỏi zíc zắc; zíc zắc trống mà bị che = đi ngược => ngắt bơm (chạm GND = có người)
#define PIN_PUMP          0   // MOSFET / relay bơm phun sát trùng 12-24V
#define PIN_LEVEL         21  // phao báo mức bình (nối GND, dùng pull-up nội). Mặc định chạm GND = sắp hết. Không lắp thì để trống.

// ---- UART cấu hình radar RD-03 (ô tắm). OT1 vẫn nối như trên để báo có người. ----
#define PIN_RD_RX     20  // C3 nhận  <- chân TX của RD-03
#define PIN_RD_TX     5   // C3 gửi   -> chân RX của RD-03 (chỉ ô tắm)
#define RD_CAL_TRIG_X10  40   // hiệu chỉnh tự động: ngưỡng kích hoạt = nhiễu x 4,0
#define RD_CAL_HOLD_X10  15   //                     ngưỡng duy trì  = nhiễu x 1,5
#define RD_CAL_TIMEOUT_MS 90000

#define PIN_LED      8        // LED xanh onboard của C3 SuperMini (sáng khi mức THẤP)
#define LED_ACTIVE_LOW true

// ---- Giá trị mặc định (S3 gửi xuống giá trị cài trên Hub, node lưu lại trong flash) ----
#define DEF_TARGET_L        20.0f   // lít nước cần đạt (tính khi có người trong ô)
#define DEF_NOPRES_S         5.0f   // xả nước khi không có người quá chừng này giây => KHÔNG ĐẠT
#define DEF_SESSION_END_S   30      // không người (và không nước) bao lâu thì kết thúc lượt
#define DEF_FAIL_REPEAT_S   10
#define DEF_SPRAY_S          5.0f   // bơm chạy thêm chừng này giây sau khi người cuối ra khỏi zíc zắc (C2)
#define DEF_WALK_S          20.0f   // đi hết đường zíc zắc (C1 -> C2) tối đa chừng này giây
#define DEF_FLOW_ERR_S     120      // có người liên tục mà cảm biến lưu lượng không ra xung quá chừng này giây => lỗi (0 = tắt)
#define DEF_C2_HOLD_S        5      // C2 thấy người đi ngược ra: C1 không đếm/không bật bơm trong chừng này giây

#define DEF_PULSES_PER_L   450.0f   // YF-S201: F(Hz) = 7,5 x Q(L/phút) => 450 xung mỗi lít
#define MIN_FLOW_LPM         0.3f   // dưới mức này coi như nước không chảy
#define PRESENCE_HOLD_MS    1000    // mất tín hiệu radar ngắn hơn chừng này vẫn coi là có người
#define SENSOR_DEBOUNCE_MS    40    // lọc dội tiếp điểm relay của E3JK (thời gian đáp ứng cảm biến 20 ms)
#define C1_MIN_GAP_MS        600    // 2 lượt C1 cách nhau ít hơn chừng này coi là 1 người
#define C1_STUCK_MS        30000    // C1 bị che liên tục quá chừng này (vật cản) thì không giữ bơm nữa
#define C2_FWD_MIN_MS       1500    // người đi xuôi phải mất ít nhất chừng này từ C1 tới C2
#define LEVEL_DEBOUNCE_MS   3000
#define FLOW_MAX_LPM        40.0f   // lưu lượng đọc được trên mức này (vòi sen không thể đạt) => lỗi cảm biến lưu lượng
#define FLOW_MAX_HOLD_MS    5000
#define RD_SILENT_MS       10000    // radar không gửi gì qua UART chừng này => hỏi thử radar
#define RD_PROBE_MS        20000    // chu kỳ hỏi thử radar (chỉ khi ô trống, không có người)
#define RD_PROBE_FAILS         2    // hỏi thử hỏng liên tiếp chừng này lần => lỗi radar

#define TICK_MS          100
#define STATUS_MS       2000        // chu kỳ gửi trạng thái về S3
#define LINK_LOST_MS   12000        // không nghe S3 chừng này thì dò lại kênh
