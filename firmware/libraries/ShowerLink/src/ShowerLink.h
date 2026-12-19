#pragma once
/*
 * ShowerLink: giao thức ESP-NOW giữa các node ESP32-C3 (ô tắm, trạm xà phòng) và bộ trung tâm ESP32-S3
 * của một phòng tắm. Dùng chung cho demo 06_shower_node_c3 và 07_shower_gateway_s3.
 *
 *  - Không dùng mã hóa của ESP-NOW (giới hạn 6-17 peer), thay vào đó MỖI gói có mã xác thực
 *    HMAC-SHA256 (cắt 12 byte) bằng khóa của phòng => gói giả hoặc của phòng khác bị bỏ.
 *  - Chống phát lại: khi node khởi động (hoặc S3 khởi động lại) node gửi HELLO kèm số ngẫu nhiên,
 *    S3 trả WELCOME với "nonce phiên" mới; mọi gói sau đó mang nonce này và số thứ tự (seq) tăng dần.
 *    Gói có nonce cũ hoặc seq không tăng bị bỏ.
 *  - Sự kiện quan trọng (quẹt thẻ, đạt, không đạt, bản ghi lượt tắm, phun xà phòng...) có mã eid,
 *    node gửi lại tới khi S3 trả ACK; S3 bỏ trùng theo eid.
 *  - Node -> S3: unicast tới MAC của S3 (có thử lại ở tầng MAC). S3 -> node: broadcast, trường
 *    "node" trong header là node đích (0 = mọi node) => không giới hạn số peer.
 */
#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_arduino_version.h>
#include <mbedtls/md.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

namespace sl {

constexpr uint8_t MAGIC = 0xB7, VER = 3;
constexpr size_t TAG_LEN = 12;
constexpr size_t MAX_PKT = 250;          // giới hạn của ESP-NOW
constexpr uint8_t MAX_NODES = 30;        // số node tối đa mỗi phòng (ô tắm + trạm xà phòng)

enum Type : uint8_t { M_HELLO = 1, M_WELCOME = 2, M_STATUS = 3, M_EVT = 4, M_ACK = 5, M_CFG = 6, M_CMD = 7, M_NACK = 8, M_SETUP = 9 };
enum Role : uint8_t { ROLE_STALL = 1, ROLE_SOAP = 2, ROLE_GW = 9 };

// Loại sự kiện node -> S3
enum EvKind : uint8_t {
  EV_CARD = 1,        // ô tắm: quẹt thẻ, chờ S3 trả kết quả (có phun xà phòng chưa)
  EV_FAIL = 2,        // ô tắm: chuyển KHÔNG ĐẠT (xả nước khi không có người)
  EV_PASS = 3,        // ô tắm: ĐẠT (S3 ghi nhận để mở cửa khu sạch)
  EV_SESSION = 4,     // ô tắm: bản ghi lượt tắm
  EV_SAY = 5,         // nhờ loa trung tâm đọc câu nhắc (arg = Say)
  EV_SOAP_CARD = 6,   // trạm xà phòng: quẹt thẻ, đang chờ người đứng vào
  EV_SOAP_DONE = 7,   // trạm xà phòng: phun xong (result 1 = đủ, 0 = chưa đủ), value_ds = số 1/10 giây đã phun
  EV_SOAP_LEVEL = 8,  // trạm xà phòng: mức bình (arg 1 = sắp hết, 0 = bình thường)
};
enum Say : uint8_t { SAY_CARD_NEED = 1, SAY_FAIL_REPEAT = 2, SAY_SOAP_LOW = 3 };
// Kết quả trong ACK của EV_CARD
enum : uint8_t { R_ACCEPT = 1, R_SOAP_OK = 2, R_SOAP_WAIVED = 4 };
// Tình trạng xà phòng của lượt tắm
enum Soap : uint8_t { SOAP_NA = 0, SOAP_OK = 1, SOAP_NONE = 2, SOAP_WAIVED = 3, SOAP_UNKNOWN = 4 };
// Lệnh S3 -> node
enum Cmd : uint8_t { CMD_RESET = 1, CMD_PRIME = 2 };
// Cờ trong ACK (trạng thái S3)
enum : uint8_t { GW_HUB_ONLINE = 1, GW_SOAP_REQUIRED = 2 };
// Cờ trạng thái node
enum : uint8_t { F_PRESENT = 1, F_FLOWING = 2, F_VALVE = 4, F_SOAP_OK = 8, F_CHECKING = 16,   // ô tắm
                 F_LEVEL_LOW = 2, F_PUMPING = 4 };                                               // trạm xà phòng

struct __attribute__((packed)) Hdr {
  uint8_t magic, ver, type, role, room, node;   // node: node gửi (node->S3) hoặc node đích (S3->node, 0 = tất cả)
  uint16_t len;                                  // độ dài payload
  uint32_t nonce, seq;
};
struct __attribute__((packed)) Hello { uint32_t rnd; uint8_t group; char fw[12]; };
struct __attribute__((packed)) Welcome { uint32_t rnd, nonce; uint8_t channel; };
struct __attribute__((packed)) Status {
  uint8_t state, flags, cfgVer, fails;
  uint16_t count;                   // số lượt đạt (ô tắm) / số lần phun (trạm)
  uint16_t water_dl, target_dl;     // lượng nước (1/10 lít)
  uint16_t flow_clpm;               // lưu lượng (1/100 lít/phút)
  uint16_t nopres_ds;               // thời gian xả nước khi không có người (1/10 giây)
  char uid[21];                     // thẻ đang gắn với ô / thẻ vừa quẹt ở trạm
  uint8_t setupFlags, group;        // cài đặt phần cứng của node (SF_*), nhóm cửa 1/2
  uint16_t ppl_x10;                 // số xung/lít x10 của cảm biến lưu lượng
  // Radar RD-03 cấu hình qua UART (VER 3)
  uint8_t rdFlags;                  // RDF_*
  uint8_t rdMin, rdMax;             // cổng gần nhất / xa nhất đang dùng (mỗi cổng 0,7 m)
  uint8_t rdSens;                   // độ nhạy 1-10 (5 = ngưỡng gốc / ngưỡng vừa hiệu chỉnh)
  uint8_t rdDelay;                  // giây giữ "có người" sau khi mất mục tiêu (255 = từ 255 trở lên)
  uint8_t rdCal;                    // tiến độ hiệu chỉnh tự động 0-100
  uint16_t rdDist_cm;               // khoảng cách mục tiêu (0 = không có / không đọc được)
};
enum : uint8_t { RDF_UART = 1, RDF_CALIBRATING = 2, RDF_CAL_ERR = 4, RDF_CALIBRATED = 8 };
enum : uint8_t { SF_RADAR_HIGH = 1, SF_LEVEL_GND_LOW = 2 };
struct __attribute__((packed)) Evt {
  uint16_t eid;
  uint8_t kind, arg, result, soap;
  uint16_t water_dl, target_dl, fails, value_ds;
  uint32_t duration_s, age_s;       // age_s: sự kiện đã xảy ra cách đây bao nhiêu giây (lúc gửi)
  char uid[21];
};
struct __attribute__((packed)) Ack { uint16_t eid; uint8_t result, gwFlags; };   // eid 0 = trả lời STATUS
struct __attribute__((packed)) Cfg {
  uint8_t ver, valveMode, offlineAccept, reserved;
  uint16_t target_dl, nopres_ds, sessionEnd_s, failRepeat_s, cardRepeat_s;   // ô tắm
  uint16_t spray_ds, soapMin_ds, soapArm_s;                                  // trạm xà phòng
};
struct __attribute__((packed)) CmdMsg { uint8_t id, cmd; uint16_t arg; };
// Cài đặt phần cứng từng node từ Hub (qua S3). 0xFF / 0 = giữ nguyên.
struct __attribute__((packed)) SetupMsg {
  uint8_t id, newNode, group, radarHigh, levelGndLow; uint16_t ppl_x10;
  uint8_t rdMin, rdMax, rdSens, rdDelay, rdAction;   // radar RD-03 (0xFF = giữ nguyên); rdAction RDA_*
};
enum : uint8_t { RDA_NONE = 0, RDA_CALIBRATE = 1, RDA_FACTORY = 2 };
// S3 không nhận ra phiên của node (vd S3 vừa khởi động lại): nhắc lại nonce + seq của gói node vừa gửi để node tin
struct __attribute__((packed)) Nack { uint32_t nonce, echoSeq; };

// Khóa phòng 32 byte = SHA-256("shower-link-v1|" + chuỗi khóa)
inline void deriveKey(const char *pass, uint8_t key[32]) {
  String s = String("shower-link-v1|") + pass;
  mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)s.c_str(), s.length(), key);
}

inline void hmac(const uint8_t key[32], const uint8_t *data, size_t len, uint8_t out[32]) {
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, 32, data, len, out);
}

// Gói hoàn chỉnh: Hdr + payload + tag. Trả về tổng độ dài.
inline size_t seal(uint8_t *buf, const uint8_t key[32]) {
  Hdr *h = (Hdr *)buf;
  size_t n = sizeof(Hdr) + h->len;
  uint8_t mac[32];
  hmac(key, buf, n, mac);
  memcpy(buf + n, mac, TAG_LEN);
  return n + TAG_LEN;
}

// Kiểm tra định dạng + mã xác thực. Trả con trỏ header nếu hợp lệ.
inline const Hdr *verify(const uint8_t *buf, size_t len, const uint8_t key[32], uint8_t room) {
  if (len < sizeof(Hdr) + TAG_LEN) return nullptr;
  const Hdr *h = (const Hdr *)buf;
  if (h->magic != MAGIC || h->ver != VER || h->room != room) return nullptr;
  if (sizeof(Hdr) + h->len + TAG_LEN != len) return nullptr;
  uint8_t mac[32];
  hmac(key, buf, sizeof(Hdr) + h->len, mac);
  uint8_t diff = 0;
  for (size_t i = 0; i < TAG_LEN; i++) diff |= mac[i] ^ buf[sizeof(Hdr) + h->len + i];
  return diff ? nullptr : h;
}

template <typename T> inline const T *payload(const Hdr *h) {
  return h->len >= sizeof(T) ? (const T *)((const uint8_t *)h + sizeof(Hdr)) : nullptr;
}

// ---- Nhận gói ESP-NOW: callback chạy trong task WiFi, chép vào hàng đợi để loop() xử lý ----
struct Rx { uint8_t mac[6]; uint8_t len; uint8_t data[MAX_PKT]; };
inline QueueHandle_t &rxQueue() { static QueueHandle_t q = nullptr; return q; }

inline void pushRx(const uint8_t *mac, const uint8_t *data, int len) {
  if (!rxQueue() || len <= 0 || len > (int)MAX_PKT || data[0] != MAGIC) return;
  Rx r;
  memcpy(r.mac, mac, 6);
  r.len = len;
  memcpy(r.data, data, len);
  xQueueSend(rxQueue(), &r, 0);
}
#if ESP_ARDUINO_VERSION_MAJOR >= 3
inline void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) { pushRx(info->src_addr, data, len); }
#else
inline void onRecv(const uint8_t *mac, const uint8_t *data, int len) { pushRx(mac, data, len); }
#endif

static const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

inline bool addPeer(const uint8_t *mac) {
  if (esp_now_is_peer_exist(mac)) return true;
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, mac, 6);
  p.channel = 0;              // 0 = kênh hiện tại của WiFi
  p.ifidx = WIFI_IF_STA;
  p.encrypt = false;
  return esp_now_add_peer(&p) == ESP_OK;
}

// Gọi SAU khi WiFi đã ở chế độ STA
inline bool begin() {
  if (!rxQueue()) rxQueue() = xQueueCreate(16, sizeof(Rx));
  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_recv_cb(onRecv);
  return addPeer(BCAST);
}

inline bool recv(Rx &r) { return rxQueue() && xQueueReceive(rxQueue(), &r, 0) == pdTRUE; }

inline bool send(const uint8_t *mac, const uint8_t *buf, size_t len) {
  if (!addPeer(mac)) return false;
  return esp_now_send(mac, buf, len) == ESP_OK;
}

// Đổi kênh radio (node dò kênh; S3 không có WiFi thì đứng ở kênh cài đặt)
inline void setChannel(uint8_t ch) {
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);
}
inline uint8_t channel() {
  uint8_t ch = 0;
  wifi_second_chan_t s;
  esp_wifi_get_channel(&ch, &s);
  return ch;
}

inline String macStr(const uint8_t *m) {
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  return b;
}

}  // namespace sl
