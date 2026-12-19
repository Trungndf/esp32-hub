// Node ESP32-C3 SuperMini của hệ thống tắm: một firmware cho cả 2 vai trò
//   - "o"       : ô tắm (RC522 + radar RD-03 + cảm biến lưu lượng YF-S201 + van điện từ)
//   - "xaphong" : trạm phun xà phòng (RC522 + cảm biến người + bơm + van + phao báo mức bình)
// Vai trò, số node, số phòng, khóa phòng... cài qua Serial (115200) và lưu trong flash, xem README.
// KHÔNG dùng GPIO2/8/9 (chân strapping, GPIO8 là LED onboard), GPIO18/19 (USB nạp code).
#pragma once
#include <Arduino.h>

// ---- RC522 (SPI) – chung cho cả 2 vai trò ----
#define PIN_RC_SCK   4
#define PIN_RC_MISO  5
#define PIN_RC_MOSI  6
#define PIN_RC_SS    7
#define PIN_RC_RST   10

// ---- Ô tắm ----
#define PIN_RADAR    3    // RD-03 chân OT1 (mặc định mức CAO = có người, đổi bằng lệnh "radar 0")
#define PIN_FLOW     1    // YF-S201 dây vàng qua cầu chia áp 10k/20k (5V -> 3,3V)
#define PIN_VALVE    0    // cổng MOSFET van điện từ 12V thường đóng (qua 100 ohm, kéo xuống 10k)

// ---- Trạm xà phòng ----
#define PIN_SOAP_PRESENCE 3   // radar RD-03 OT1 hoặc cảm biến hồng ngoại (IR thường mức THẤP khi có vật: "radar 0")
#define PIN_SOAP_PUMP     0   // MOSFET bơm định lượng / bơm màng 12-24V
#define PIN_SOAP_VALVE    1   // MOSFET van điện từ đường xà phòng (mở cùng lúc với bơm)
#define PIN_SOAP_LEVEL    21  // phao báo mức bình (nối GND, dùng pull-up nội). Mặc định chạm GND = sắp hết.

// ---- UART cấu hình radar RD-03 (cả 2 vai trò). OT1 vẫn nối như trên để báo có người. ----
#define PIN_RD_RX     20  // C3 nhận  <- chân TX của RD-03
#define PIN_RD_TX_O   21  // ô tắm: C3 gửi -> chân RX của RD-03
#define PIN_RD_TX_XP  2   // trạm xà phòng: C3 gửi -> RX của RD-03 (GPIO21 đã dùng cho phao)
#define RD_CAL_TRIG_X10  40   // hiệu chỉnh tự động: ngưỡng kích hoạt = nhiễu x 4,0
#define RD_CAL_HOLD_X10  15   //                     ngưỡng duy trì  = nhiễu x 1,5
#define RD_CAL_TIMEOUT_MS 90000

#define PIN_LED      8        // LED xanh onboard của C3 SuperMini (sáng khi mức THẤP)
#define LED_ACTIVE_LOW true

// ---- Giá trị mặc định (S3 gửi xuống giá trị cài trên Hub, node lưu lại trong flash) ----
#define DEF_TARGET_L        20.0f   // lít nước cần đạt (khi có người + đã quẹt thẻ hợp lệ)
#define DEF_NOPRES_S         5.0f   // xả nước khi không có người quá chừng này giây => KHÔNG ĐẠT
#define DEF_SESSION_END_S   30      // không người (và không nước) bao lâu thì kết thúc lượt
#define DEF_FAIL_REPEAT_S   10
#define DEF_CARD_REPEAT_S    8
#define DEF_VALVE_MODE       1      // 0: không điều khiển van (luôn mở) 1: chỉ mở van khi đã quẹt thẻ hợp lệ
#define DEF_OFFLINE_ACCEPT   1      // mất liên lạc S3 khi quẹt thẻ: 1 = vẫn cho tắm (ghi "không rõ xà phòng")
#define DEF_SPRAY_S         15.0f   // thời gian phun xà phòng mỗi người
#define DEF_SOAP_MIN_S      10.0f   // phun ít nhất chừng này giây mới tính là đã phun
#define DEF_SOAP_ARM_S      20      // quẹt thẻ xong có chừng này giây để đứng vào vị trí phun

#define DEF_PULSES_PER_L   450.0f   // YF-S201: F(Hz) = 7,5 x Q(L/phút) => 450 xung mỗi lít
#define MIN_FLOW_LPM         0.3f   // dưới mức này coi như nước không chảy
#define PRESENCE_HOLD_MS    1000    // mất tín hiệu radar ngắn hơn chừng này vẫn coi là có người
#define SOAP_LEAVE_MS       3000    // đang phun mà rời vị trí quá 3 s thì kết thúc lượt phun
#define SOAP_REPEAT_OK_MS  60000    // cùng thẻ vừa phun đủ trong 60 s, quẹt lại không phun nữa
#define LEVEL_DEBOUNCE_MS   3000

#define TICK_MS          100
#define STATUS_MS       2000        // chu kỳ gửi trạng thái về S3
#define LINK_LOST_MS   12000        // không nghe S3 chừng này thì dò lại kênh
#define CARD_WAIT_MS    2000        // chờ S3 trả kết quả quẹt thẻ
