/*
 * Demo 7 - Bộ trung tâm ESP32-S3 N16R8 của một phòng tắm (hệ thống tắm có kiểm soát)
 *
 *  - Các node ESP32-C3 (demo 06: ô tắm, trạm phun xà phòng) gửi dữ liệu về đây qua ESP-NOW,
 *    mỗi gói có mã HMAC theo khóa phòng, chống phát lại bằng nonce phiên + số thứ tự.
 *  - Loa trung tâm (MAX98357A) đọc thông báo cho mọi ô: "Ô tắm số N. Bạn tắm chưa đạt...".
 *  - Xà phòng: trạm phun báo "đã phun" theo thẻ. Ô tắm hỏi S3 khi có người quẹt thẻ: thẻ chưa phun
 *    trong soap_valid_s giây => không nhận thẻ, loa đọc "quay lại trạm phun xà phòng", báo app.
 *    Trạm xà phòng hết dung dịch / mất kết nối => tạm miễn kiểm tra (lượt tắm ghi "miễn").
 *  - Cửa khu sạch (1 hoặc 2 cửa, lệnh "socua 2"): quẹt thẻ có lượt ĐẠT trong door_valid_s giây và
 *    chưa dùng => mở khóa door_open_s giây. Chế độ 2 cửa: cửa 1 chỉ nhận lượt đạt của ô nhóm 1
 *    (vd Nam), cửa 2 của nhóm 2 (Nữ). Cửa mở quá door_alarm_s => còi + báo app.
 *    Nút mở bên trong luôn mở được cửa (thoát hiểm), kể cả khi cửa đang ở chế độ khóa.
 *  - Mọi sự kiện (lượt tắm, không đạt, phun xà phòng, cửa...) ghi vào flash (LittleFS) trước rồi
 *    gửi Hub, chỉ xóa khi Hub trả event_ack => mất mạng vẫn không mất dữ liệu (tối đa 2000 sự kiện).
 *  - Các mốc thời gian cài trên trang Hub (lệnh shower_config), S3 lưu và gửi xuống các node.
 *
 * Lệnh Serial 115200 (gõ "help"): status | nodes | khoa <chuỗi> | phong <n> | kenh <1-13> | socua 1|2
 *  | rele 1|0 | cua <uid> [1|2] | xp <uid> (giả lập đã phun xà phòng) | play <0-11> [ô] | khoidong
 */
#include <HubClient.h>
#include <Preferences.h>
#include <SPI.h>
#include <MFRC522.h>
#include <LittleFS.h>
#include <vector>
#include <algorithm>
#include <time.h>
#include <ShowerLink.h>
#include "gateway_config.h"
#include "gateway_audio.h"
#include "oled.h"

#define FW_NAME "shower-gateway"
#define FW_VERSION "1.2.0"
using namespace sl;

HubClient hub;
bool hubOk = false;
Preferences prefs;
MiniOled oled;
char bootId[9];
bool pushNow = false;

// ---------------------------------------------------------------- cấu hình ----
struct Setup {
  uint8_t room = 1, channel = 1, doors = 1;
  String key = "doi-khoa-phong-nay";
  bool relayHigh = RELAY_ACTIVE_HIGH_DEFAULT;
} su;
bool defaultKey = false;
uint8_t key[32];

float targetL = DEF_TARGET_L, nopresS = DEF_NOPRES_S, sessionEndS = DEF_SESSION_END_S, failRepeatS = DEF_FAIL_REPEAT_S,
      cardRepeatS = DEF_CARD_REPEAT_S, valveMode = DEF_VALVE_MODE, offlineAccept = DEF_OFFLINE_ACCEPT,
      doorValidS = DEF_DOOR_VALID_S, doorOpenS = DEF_DOOR_OPEN_S, doorAlarmS = DEF_DOOR_ALARM_S,
      soapRequired = DEF_SOAP_REQUIRED, soapValidS = DEF_SOAP_VALID_S, sprayS = DEF_SPRAY_S, soapMinS = DEF_SOAP_MIN_S,
      soapArmS = DEF_SOAP_ARM_S, volumePct = DEF_VOLUME;
uint8_t cfgVer = 1;

struct CfgItem { const char *key, *pref; float *var, lo, hi; bool node; };
static const CfgItem CFG_ITEMS[] = {
  {"target_l", "targetL", &targetL, 1, 200, true},
  {"nopres_s", "nopres", &nopresS, 0.5f, 60, true},
  {"session_end_s", "sessend", &sessionEndS, 5, 600, true},
  {"fail_repeat_s", "failrep", &failRepeatS, 3, 120, true},
  {"card_repeat_s", "cardrep", &cardRepeatS, 3, 120, true},
  {"valve_mode", "valve", &valveMode, 0, 1, true},
  {"offline_accept", "offacc", &offlineAccept, 0, 1, true},
  {"door_valid_s", "doorvalid", &doorValidS, 60, 7200, false},
  {"door_open_s", "dooropen", &doorOpenS, 1, 30, false},
  {"door_alarm_s", "dooralarm", &doorAlarmS, 0, 600, false},
  {"soap_required", "soapreq", &soapRequired, 0, 1, false},
  {"soap_valid_s", "soapvalid", &soapValidS, 60, 7200, false},
  {"spray_s", "spray", &sprayS, 3, 60, true},
  {"soap_min_s", "soapmin", &soapMinS, 1, 60, true},
  {"soap_arm_s", "soaparm", &soapArmS, 5, 120, true},
  {"volume", "volume", &volumePct, 10, 100, false},
};
static inline uint32_t sec2ms(float v) { return (uint32_t)(v * 1000.0f + 0.5f); }
static float r1(float v) { return roundf(v * 10) / 10; }

static Cfg nodeCfg() {
  Cfg c = {};
  c.ver = cfgVer;
  c.valveMode = valveMode >= 0.5f;
  c.offlineAccept = offlineAccept >= 0.5f;
  c.target_dl = (uint16_t)(targetL * 10 + 0.5f);
  c.nopres_ds = (uint16_t)(nopresS * 10 + 0.5f);
  c.sessionEnd_s = (uint16_t)sessionEndS;
  c.failRepeat_s = (uint16_t)failRepeatS;
  c.cardRepeat_s = (uint16_t)cardRepeatS;
  c.spray_ds = (uint16_t)(sprayS * 10 + 0.5f);
  c.soapMin_ds = (uint16_t)(min(soapMinS, sprayS) * 10 + 0.5f);
  c.soapArm_s = (uint16_t)soapArmS;
  return c;
}

// ------------------------------------------------- hàng đợi sự kiện lên Hub (flash) ----
bool fsOk = false;
std::vector<uint32_t> fsq;          // số thứ tự các file /q/<n> chờ gửi (cũ trước)
std::vector<String> ramq;           // dùng khi flash lỗi
uint32_t fsqNext = 1, evSeq = 0;
String inflightKey;
uint32_t inflightMs = 0;

static String qPath(uint32_t n) { return "/q/" + String(n); }

static bool timeSynced() { return time(nullptr) > 1700000000; }

// Ghi sự kiện chờ gửi Hub. "key" là sid (lượt tắm) hoặc eid (sự kiện khác) để khớp event_ack.
static void hubQueue(JsonDocument &d) {
  String id = String(bootId) + "-" + String(++evSeq);
  if (d["kind"] == "shower_session") d["sid"] = id; else d["eid"] = id;
  uint32_t ago = d["ago_s"] | 0;
  if (timeSynced()) d["_ep"] = (uint32_t)time(nullptr) - ago;
  d["_bt"] = bootId;
  d["_ms"] = millis() - ago * 1000UL;
  d.remove("ago_s");
  String s;
  serializeJson(d, s);
  if (fsOk) {
    while (fsq.size() >= FSQ_MAX) { LittleFS.remove(qPath(fsq.front())); fsq.erase(fsq.begin()); }
    File f = LittleFS.open(qPath(fsqNext), "w");
    if (f && f.print(s) == s.length()) { f.close(); fsq.push_back(fsqNext++); pushNow = true; return; }
    if (f) f.close();
    Serial.println("[fsq] ghi flash loi, giu trong RAM");
  }
  if (ramq.size() >= 100) ramq.erase(ramq.begin());
  ramq.push_back(s);
}

static size_t hubQueued() { return fsq.size() + ramq.size(); }

static void fsqBegin() {
  fsOk = LittleFS.begin(true);   // phân vùng "spiffs" (~10 MB) của bảng 16MB
  if (!fsOk) { Serial.println("[fsq] LittleFS LOI: su kien chi giu trong RAM"); return; }
  LittleFS.mkdir("/q");
  File dir = LittleFS.open("/q");
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String n = f.name();
    n = n.substring(n.lastIndexOf('/') + 1);
    uint32_t v = n.toInt();
    if (v) fsq.push_back(v);
    f.close();
  }
  std::sort(fsq.begin(), fsq.end());
  if (!fsq.empty()) fsqNext = fsq.back() + 1;
  Serial.printf("[fsq] LittleFS OK, %u su kien cho gui Hub (dung %u/%u KB)\n", (unsigned)fsq.size(),
                (unsigned)(LittleFS.usedBytes() / 1024), (unsigned)(LittleFS.totalBytes() / 1024));
}

static void hubFlush(uint32_t now) {
  if (!hubOk || !hub.connected() || !hubQueued()) return;
  if (inflightKey.length() && now - inflightMs < HUB_RESEND_MS) return;
  String s;
  bool fromFs = !ramq.size() && !fsq.empty();
  if (fromFs) {
    File f = LittleFS.open(qPath(fsq.front()), "r");
    if (!f) { fsq.erase(fsq.begin()); return; }
    s = f.readString();
    f.close();
  } else s = ramq.front();
  JsonDocument d;
  if (deserializeJson(d, s)) {   // hỏng: bỏ
    if (fromFs) { LittleFS.remove(qPath(fsq.front())); fsq.erase(fsq.begin()); } else ramq.erase(ramq.begin());
    return;
  }
  uint32_t ago = 0;
  if (!d["_ep"].isNull() && timeSynced()) ago = (uint32_t)time(nullptr) - d["_ep"].as<uint32_t>();
  else if (d["_bt"] == bootId) ago = (now - d["_ms"].as<uint32_t>()) / 1000;
  if (ago > 30 * 86400) ago = 0;
  d.remove("_ep"); d.remove("_bt"); d.remove("_ms");
  d["ago_s"] = ago;
  if (d["kind"] == "shower_session") d["ended_ago_s"] = ago;
  d["type"] = "event";
  if (hub.sendJson(d)) {
    inflightKey = d["sid"].isNull() ? d["eid"].as<String>() : d["sid"].as<String>();
    inflightMs = now;
  }
}

static void hubAck(const String &k) {
  if (!k.length() || k != inflightKey) return;
  inflightKey = "";
  if (ramq.size()) ramq.erase(ramq.begin());
  else if (!fsq.empty()) { LittleFS.remove(qPath(fsq.front())); fsq.erase(fsq.begin()); }
  inflightMs = 0;   // gửi tiếp ngay
}

// Thẻ vừa quẹt (chỉ gửi khi đang online, để trang Hub đăng ký thẻ mới)
static void hubCard(uint8_t stall, const char *uid) {
  if (!hubOk || !hub.connected()) return;
  JsonDocument d;
  d["type"] = "event";
  d["kind"] = "card";
  d["stall"] = stall;
  d["uid"] = uid;
  hub.sendJson(d);
}

// ------------------------------------------------------------------ node ----
struct Node {
  bool used = false, hasStatus = false, offlineNotified = false;
  uint8_t id = 0, role = 0, group = 1;
  uint8_t mac[6] = {0};
  uint32_t nonce = 0, lastSeq = 0, lastSeenMs = 0, lastHelloMs = 0, lastNackMs = 0, lastCfgMs = 0;
  uint16_t seenEid[16] = {0};
  uint8_t seenRes[16] = {0}, seenIdx = 0;
  Status st = {};
  char fw[12] = "";
  bool online(uint32_t now) const { return used && now - lastSeenMs < NODE_ONLINE_MS; }
};
Node nodes[MAX_NODES + 1];
uint32_t gwSeq = 0;
uint8_t cmdId = 0, setupId = 0;
uint8_t pkt[MAX_PKT];

static size_t buildFor(const Node &n, uint8_t type, const void *pl, uint16_t len, uint32_t nonceOverride = 0) {
  Hdr *h = (Hdr *)pkt;
  h->magic = MAGIC; h->ver = VER; h->type = type; h->role = ROLE_GW; h->room = su.room; h->node = n.id;
  h->len = len;
  h->nonce = nonceOverride ? nonceOverride : n.nonce;
  h->seq = ++gwSeq;
  memcpy(pkt + sizeof(Hdr), pl, len);
  return seal(pkt, key);
}
static void sendTo(const Node &n, uint8_t type, const void *pl, uint16_t len) {
  size_t k = buildFor(n, type, pl, len);
  send(BCAST, pkt, k);
}

static bool soapWaived(uint32_t now) {
  if (soapRequired < 0.5f) return true;
  bool anyStation = false, anyGood = false;
  for (auto &n : nodes)
    if (n.used && n.role == ROLE_SOAP) {
      anyStation = true;
      if (n.online(now) && !(n.st.flags & F_LEVEL_LOW)) anyGood = true;
    }
  return !anyStation || !anyGood;   // chưa có trạm hoặc mọi trạm hết dung dịch/mất kết nối
}

static uint8_t gwFlags(uint32_t now) {
  return (hubOk && hub.connected() ? GW_HUB_ONLINE : 0) | (!soapWaived(now) ? GW_SOAP_REQUIRED : 0);
}

// Xà phòng đã phun, theo thẻ
struct SoapRec { char uid[21]; uint32_t ms; };
static const int SOAP_MAX = 64;
SoapRec soaps[SOAP_MAX];
int soapN = 0;
static void soapAdd(const char *uid, uint32_t ms) {
  SoapRec &r = soaps[soapN++ % SOAP_MAX];
  strlcpy(r.uid, uid, sizeof(r.uid));
  r.ms = ms ? ms : 1;
}
static bool soapOk(const char *uid, uint32_t now, uint32_t *agoS = nullptr) {
  for (int i = 0; i < SOAP_MAX && i < soapN; i++)
    if (soaps[i].ms && !strcmp(soaps[i].uid, uid) && now - soaps[i].ms <= sec2ms(soapValidS)) {
      if (agoS) *agoS = (now - soaps[i].ms) / 1000;
      return true;
    }
  return false;
}

// Lượt ĐẠT theo thẻ (để qua cửa khu sạch, mỗi lượt đạt mở cửa một lần)
struct PassRec { char uid[21]; uint32_t ms; bool used; uint8_t group; };
static const int PASS_MAX = 64;
PassRec passes[PASS_MAX];
int passN = 0;

// ------------------------------------------------------------- sự kiện từ node ----
static uint8_t onStallEvent(Node &n, const Evt &e, uint32_t now) {
  bool fresh = e.age_s <= STALE_ANNOUNCE_S;
  uint32_t evMs = now - e.age_s * 1000UL;
  switch (e.kind) {
    case EV_CARD: {
      hubCard(n.id, e.uid);
      uint32_t ago = 0;
      bool ok = soapOk(e.uid, now, &ago), waived = soapWaived(now);
      Serial.printf("[o%u] the %s: xa phong %s\n", n.id, e.uid, ok ? "DA PHUN" : waived ? "mien" : "CHUA PHUN");
      if (ok || waived) { if (fresh) audioSay(GS_CARD_OK, n.id); return R_ACCEPT | (ok ? R_SOAP_OK : R_SOAP_WAIVED); }
      if (fresh) audioSay(GS_NO_SOAP, n.id);
      JsonDocument d;
      d["kind"] = "soap_skip";
      d["stall"] = n.id;
      d["uid"] = e.uid;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      return 0;
    }
    case EV_FAIL: {
      Serial.printf("[o%u] KHONG DAT (the %s)\n", n.id, e.uid);
      if (fresh) audioSay(GS_FAIL, n.id);
      JsonDocument d;
      d["kind"] = "stall_fail";
      d["stall"] = n.id;
      d["uid"] = e.uid;
      d["nopres_s"] = e.value_ds / 10.0f;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      return 1;
    }
    case EV_PASS:
      Serial.printf("[o%u] DAT (the %s, %.1f L)\n", n.id, e.uid, e.water_dl / 10.0f);
      if (fresh) audioSay(GS_PASS, n.id);
      if (e.uid[0]) {
        PassRec &p = passes[passN++ % PASS_MAX];
        strlcpy(p.uid, e.uid, sizeof(p.uid));
        p.ms = evMs ? evMs : 1;
        p.used = false;
        p.group = n.group;
      }
      return 1;
    case EV_SESSION: {
      static const char *RES[] = {"chua_dat", "dat", "khong_dat", "chua_dat"};
      static const char *SOAP[] = {nullptr, "ok", "none", "waived", "unknown"};
      JsonDocument d;
      d["kind"] = "shower_session";
      d["stall"] = n.id;
      d["uid"] = e.uid;
      d["result"] = RES[e.result <= 3 ? e.result : 0];
      d["water_l"] = e.water_dl / 10.0f;
      d["target_l"] = e.target_dl / 10.0f;
      d["fails"] = e.fails;
      d["duration_s"] = e.duration_s;
      if (e.soap >= 1 && e.soap <= 4) d["soap"] = SOAP[e.soap];
      if (n.group > 1 || su.doors > 1) d["group"] = n.group;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      return 1;
    }
    case EV_SAY:
      if (!fresh) return 1;
      if (e.arg == SAY_CARD_NEED) audioSay(GS_CARD_NEED, n.id);
      else if (e.arg == SAY_FAIL_REPEAT) audioSay(GS_FAIL, n.id);
      else if (e.arg == SAY_SOAP_LOW) audioSay(GS_SOAP_LOW);
      return 1;
    case EV_SOAP_CARD:
      hubCard(n.id, e.uid);
      if (fresh) audioSay(GS_SOAP_READY);
      return 1;
    case EV_SOAP_DONE: {
      Serial.printf("[xp%u] the %s phun %.1f s => %s\n", n.id, e.uid, e.value_ds / 10.0f, e.result ? "DU" : "CHUA DU");
      if (e.result && e.uid[0]) soapAdd(e.uid, evMs);
      if (fresh) audioSay(e.result ? GS_SOAP_OK : GS_SOAP_SHORT);
      if (e.arg == 1) return 1;   // trạm báo lại (thẻ vừa phun), không ghi thêm
      JsonDocument d;
      d["kind"] = "soap";
      d["station"] = n.id;
      d["uid"] = e.uid;
      d["ok"] = e.result != 0;
      d["sprayed_s"] = e.value_ds / 10.0f;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      return 1;
    }
    case EV_SOAP_LEVEL: {
      Serial.printf("[xp%u] muc binh: %s\n", n.id, e.arg ? "SAP HET" : "binh thuong");
      if (e.arg) n.st.flags |= F_LEVEL_LOW; else n.st.flags &= ~F_LEVEL_LOW;
      JsonDocument d;
      d["kind"] = "soap_low";
      d["station"] = n.id;
      d["low"] = e.arg != 0;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      pushNow = true;
      return 1;
    }
  }
  return 1;
}

static void nodeLinkEvent(Node &n, bool online) {
  JsonDocument d;
  d["kind"] = "node_link";
  d["node"] = n.id;
  d["role"] = n.role == ROLE_SOAP ? "xaphong" : "o";
  d["online"] = online;
  hubQueue(d);
}

static void handleRx(const Rx &r, uint32_t now) {
  const Hdr *h = verify(r.data, r.len, key, su.room);
  if (!h || h->role == ROLE_GW || h->node < 1 || h->node > MAX_NODES) return;
  Node &n = nodes[h->node];
  if (h->type == M_HELLO) {
    const Hello *hl = payload<Hello>(h);
    if (!hl || (n.used && now - n.lastHelloMs < 500)) return;
    bool isNew = !n.used || n.role != h->role;
    if (n.used && n.role != h->role) Serial.printf("[node] CANH BAO: so %u doi vai tro\n", h->node);
    n.used = true;
    n.id = h->node;
    n.role = h->role;
    n.group = hl->group == 2 ? 2 : 1;
    memcpy(n.mac, r.mac, 6);
    strlcpy(n.fw, hl->fw, sizeof(n.fw));
    n.nonce = esp_random() | 1;
    n.lastSeq = 0;
    n.lastHelloMs = n.lastSeenMs = now;
    memset(n.seenEid, 0, sizeof(n.seenEid));
    n.hasStatus = false;
    Welcome w = {hl->rnd, n.nonce, sl::channel()};
    sendTo(n, M_WELCOME, &w, sizeof(w));
    Serial.printf("[node] %s so %u (nhom %u, fw %s) %s ket noi\n", n.role == ROLE_SOAP ? "tram xa phong" : "o tam", n.id,
                  n.group, n.fw, macStr(r.mac).c_str());
    if (n.offlineNotified) { n.offlineNotified = false; nodeLinkEvent(n, true); }
    if (isNew) pushNow = true;
    return;
  }
  if (!n.used || h->nonce != n.nonce || h->role != n.role) {   // không nhận ra phiên: bảo node chào lại
    if (now - n.lastNackMs > 500) {
      n.lastNackMs = now;
      Nack k = {h->nonce, h->seq};
      Node tmp;
      tmp.id = h->node;
      size_t len = buildFor(tmp, M_NACK, &k, sizeof(k), h->nonce ? h->nonce : 1);
      send(BCAST, pkt, len);
    }
    return;
  }
  if (h->seq <= n.lastSeq) return;   // phát lại
  n.lastSeq = h->seq;
  n.lastSeenMs = now;
  if (h->type == M_STATUS) {
    const Status *s = payload<Status>(h);
    if (!s) return;
    bool changed = !n.hasStatus || s->state != n.st.state || s->flags != n.st.flags || strcmp(s->uid, n.st.uid);
    n.st = *s;
    n.hasStatus = true;
    if (changed) pushNow = true;
    Ack a = {0, 0, gwFlags(now)};
    sendTo(n, M_ACK, &a, sizeof(a));
    if (s->cfgVer != cfgVer && now - n.lastCfgMs > 1000) {
      n.lastCfgMs = now;
      Cfg c = nodeCfg();
      sendTo(n, M_CFG, &c, sizeof(c));
    }
    return;
  }
  if (h->type == M_EVT) {
    const Evt *e = payload<Evt>(h);
    if (!e || !e->eid) return;
    uint8_t res = 0;
    bool dup = false;
    for (int i = 0; i < 16; i++) if (n.seenEid[i] == e->eid) { dup = true; res = n.seenRes[i]; break; }
    if (!dup) {
      res = onStallEvent(n, *e, now);
      n.seenEid[n.seenIdx] = e->eid;
      n.seenRes[n.seenIdx] = res;
      n.seenIdx = (n.seenIdx + 1) % 16;
    }
    Ack a = {e->eid, res, gwFlags(now)};
    sendTo(n, M_ACK, &a, sizeof(a));
  }
}

static void sendCmd(uint8_t role, uint8_t id, uint8_t cmd, uint16_t arg) {
  CmdMsg c = {++cmdId, cmd, arg};
  uint32_t now = millis();
  for (auto &n : nodes)
    if (n.online(now) && n.role == role && (!id || n.id == id))
      for (int k = 0; k < 2; k++) sendTo(n, M_CMD, &c, sizeof(c));
}

// Radar RD-03 của node (chỉ khi node nối được UART radar)
static void addRadarTele(JsonObject t, const String &px, const Status &st) {
  bool uart = st.rdFlags & RDF_UART;
  t[px + "rd_uart"] = uart;
  if (!uart) return;
  t[px + "rd_min"] = st.rdMin;
  t[px + "rd_max"] = st.rdMax;
  t[px + "rd_sens"] = st.rdSens;
  t[px + "rd_delay"] = st.rdDelay;
  t[px + "rd_dist_cm"] = st.rdDist_cm;
  t[px + "rd_cal"] = (st.rdFlags & RDF_CALIBRATING) ? (int)st.rdCal : -1;
  t[px + "rd_cal_err"] = (st.rdFlags & RDF_CAL_ERR) != 0;
  t[px + "rd_calibrated"] = (st.rdFlags & RDF_CALIBRATED) != 0;
}

// Cài đặt phần cứng của một node từ Hub: lệnh node_setup {node, new_node, group, radar_high, level_gnd_low, pulses_per_l}
static bool nodeSetup(JsonObject p, String &msg) {
  uint32_t now = millis();
  int id = p["node"] | 0;
  if (id < 1 || id > MAX_NODES || !nodes[id].online(now)) { msg = "node " + String(id) + " khong ket noi"; return false; }
  Node &n = nodes[id];
  if (!++setupId) ++setupId;
  SetupMsg m = {setupId, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0xFF, 0xFF, 0xFF, 0xFF, RDA_NONE};
  int nn = p["new_node"] | 0;
  if (nn && nn != id) {
    if (nn < 1 || nn > MAX_NODES) { msg = "so moi 1-30"; return false; }
    if (nodes[nn].online(now)) { msg = "so " + String(nn) + " dang duoc node khac dung"; return false; }
    m.newNode = nn;
  }
  if (!p["group"].isNull()) { int g = p["group"]; if (g != 1 && g != 2) { msg = "nhom 1|2"; return false; } m.group = g; }
  if (!p["radar_high"].isNull()) m.radarHigh = p["radar_high"].as<bool>();
  if (!p["level_gnd_low"].isNull()) m.levelGndLow = p["level_gnd_low"].as<bool>();
  if (!p["pulses_per_l"].isNull()) {
    float v = p["pulses_per_l"] | 0.0f;
    if (v < 50 || v > 5000) { msg = "xung/lit 50-5000"; return false; }
    m.ppl_x10 = (uint16_t)(v * 10 + 0.5f);
  }
  // Radar RD-03 (node nối UART): cổng gần/xa 0-15, độ nhạy 1-10, giữ 0-254 s, hiệu chỉnh / trả ngưỡng gốc
  if (!p["radar_min_gate"].isNull()) { int v = p["radar_min_gate"]; if (v < 0 || v > 15) { msg = "cong gan 0-15"; return false; } m.rdMin = v; }
  if (!p["radar_max_gate"].isNull()) { int v = p["radar_max_gate"]; if (v < 0 || v > 15) { msg = "cong xa 0-15"; return false; } m.rdMax = v; }
  if (!p["radar_sens"].isNull()) { int v = p["radar_sens"]; if (v < 1 || v > 10) { msg = "do nhay 1-10"; return false; } m.rdSens = v; }
  if (!p["radar_delay_s"].isNull()) { int v = p["radar_delay_s"]; if (v < 0 || v > 254) { msg = "giu 0-254 s"; return false; } m.rdDelay = v; }
  String act = p["radar_action"] | "";
  if (act == "calib") m.rdAction = RDA_CALIBRATE; else if (act == "factory") m.rdAction = RDA_FACTORY;
  else if (act.length()) { msg = "radar_action calib|factory"; return false; }
  for (int k = 0; k < 3; k++) sendTo(n, M_SETUP, &m, sizeof(m));
  if (m.newNode != 0xFF || (m.group != 0xFF && m.group != n.group)) {   // node sẽ khởi động lại và chào bằng số mới
    Serial.printf("[node] so %u -> so %u, nhom %u (khoi dong lai)\n", id, m.newNode != 0xFF ? m.newNode : id, m.group != 0xFF ? m.group : n.group);
    if (m.newNode != 0xFF) n = Node();
  }
  pushNow = true;
  return true;
}

static void nodesLoop(uint32_t now) {
  Rx r;
  while (recv(r)) handleRx(r, now);
  for (auto &n : nodes) {
    if (!n.used) continue;
    bool off = now - n.lastSeenMs > NODE_OFFLINE_NOTIFY_MS;
    if (off && !n.offlineNotified) {
      n.offlineNotified = true;
      Serial.printf("[node] so %u MAT KET NOI\n", n.id);
      nodeLinkEvent(n, false);
      pushNow = true;
    }
  }
}

// ------------------------------------------------------------- cửa khu sạch ----
struct Door {
  uint8_t no = 1;
  MFRC522 *rfid = nullptr;
  bool hasReader = false, reedOpen = false, reedSeenClosed = false, alarmSent = false, btnPrev = false;
  uint8_t mode = 0;                  // 0 tự động, 1 luôn mở, 2 khóa (chỉ nút bên trong mở được)
  uint32_t openUntil = 0, openSinceMs = 0, lastAjarSayMs = 0, lastTapMs = 0, reedChangedMs = 0;
  bool reedRaw = false;
  String lastUid;
} doors[2];
uint32_t redUntil = 0, beepUntil = 0, beepPattern = 0;
static const char *DOOR_MODE[] = {"auto", "open", "locked"};

static void beep(uint32_t ms) { beepUntil = millis() + ms; }

static void doorUnlock(Door &d, float sec) {
  d.openUntil = millis() + sec2ms(sec);
  if (!d.openUntil) d.openUntil = 1;
  pushNow = true;
}

static bool doorTap(Door &d, const String &uid, String &reason, bool simulated) {
  uint32_t now = millis();
  hubCard(0, uid.c_str());
  PassRec *best = nullptr;
  bool usedOnly = false, otherGroup = false;
  for (int i = 0; i < PASS_MAX && i < passN; i++) {
    PassRec &p = passes[i];
    if (strcmp(p.uid, uid.c_str()) || now - p.ms > sec2ms(doorValidS)) continue;
    if (su.doors > 1 && p.group != d.no) { otherGroup = true; continue; }
    if (p.used) { usedOnly = true; continue; }
    if (!best || p.ms > best->ms) best = &p;
  }
  bool ok = best && d.mode != 2;
  if (d.mode == 2) reason = "Cửa đang ở chế độ khóa";
  else if (!best) reason = usedOnly ? "Lượt tắm đạt đã được dùng để qua cửa"
                         : otherGroup ? "Lượt tắm đạt thuộc khu bên kia"
                         : "Chưa có lượt tắm đạt trong " + String((int)(doorValidS / 60)) + " phút gần nhất";
  if (ok) { best->used = true; doorUnlock(d, doorOpenS); beep(120); }
  else { redUntil = now + 1500; beepPattern = now; }
  Serial.printf("[cua %u] the %s: %s%s\n", d.no, uid.c_str(), ok ? "MO CUA" : "TU CHOI - ", ok ? "" : reason.c_str());
  audioSay(ok ? GS_DOOR_OK : GS_DOOR_DENY);
  JsonDocument j;
  j["kind"] = "door";
  j["door"] = d.no == 1 ? "sach" : "sach2";
  j["uid"] = uid;
  j["allowed"] = ok;
  if (!ok) j["reason"] = reason;
  if (simulated) j["sim"] = true;
  hubQueue(j);
  return ok;
}

static void doorsBegin() {
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  for (uint8_t i = 0; i < 2; i++) { pinMode(DOOR_PINS[i].ss, OUTPUT); digitalWrite(DOOR_PINS[i].ss, HIGH); }
  SPI.begin(DOOR_SPI_SCK, DOOR_SPI_MISO, DOOR_SPI_MOSI, -1);
  pinMode(DOOR_SPI_MISO, INPUT_PULLUP);   // không có đầu đọc => đọc ra 0xFF
  for (uint8_t i = 0; i < su.doors; i++) {
    Door &d = doors[i];
    d.no = i + 1;
    d.mode = prefs.getUChar(i ? "door2mode" : "door1mode", 0);
    if (d.mode > 2) d.mode = 0;
    const DoorPins &p = DOOR_PINS[i];
    pinMode(p.relay, OUTPUT);
    digitalWrite(p.relay, su.relayHigh ? LOW : HIGH);
    pinMode(p.reed, INPUT_PULLUP);
    pinMode(p.button, INPUT_PULLUP);
    d.rfid = new MFRC522(p.ss, DOOR_RC_RST);
    d.rfid->PCD_Init();
    byte v = d.rfid->PCD_ReadRegister(MFRC522::VersionReg);
    d.hasReader = v != 0x00 && v != 0xFF;
    Serial.printf("[cua %u] RC522 SS GPIO%u: %s (0x%02X), relay GPIO%u, reed GPIO%u, nut GPIO%u, che do %s\n", d.no, p.ss,
                  d.hasReader ? "OK" : "KHONG THAY", v, p.relay, p.reed, p.button, DOOR_MODE[d.mode]);
  }
}

static void doorsLoop(uint32_t now) {
  static uint32_t lastPoll = 0;
  static uint8_t pollIdx = 0;
  bool anyOpen = false;
  for (uint8_t i = 0; i < su.doors; i++) {
    Door &d = doors[i];
    const DoorPins &p = DOOR_PINS[i];
    // nút mở bên trong (thoát ra): luôn mở được
    bool btn = digitalRead(p.button) == LOW;
    if (btn && !d.btnPrev) { Serial.printf("[cua %u] nut ben trong\n", d.no); doorUnlock(d, doorOpenS); }
    d.btnPrev = btn;
    bool unlocked = d.mode == 1 || (d.openUntil && (int32_t)(d.openUntil - now) > 0);
    if (d.openUntil && !unlocked) { d.openUntil = 0; pushNow = true; }
    digitalWrite(p.relay, unlocked == su.relayHigh ? HIGH : LOW);
    anyOpen |= unlocked;
    // công tắc cửa (reed): chạm GND = cửa đóng. Chỉ báo động khi đã từng thấy cửa đóng (có lắp reed).
    bool raw = digitalRead(p.reed) == HIGH;
    if (raw != d.reedRaw) { d.reedRaw = raw; d.reedChangedMs = now; }
    if (raw != d.reedOpen && now - d.reedChangedMs > 80) {
      d.reedOpen = raw;
      pushNow = true;
      if (!raw) { d.reedSeenClosed = true; d.alarmSent = false; }
      else d.openSinceMs = now;
    }
    if (d.reedOpen && d.reedSeenClosed && doorAlarmS > 0 && d.mode != 1 && now - d.openSinceMs > sec2ms(doorAlarmS)) {
      if ((now / 500) % 4 == 0) beep(150);
      if (now - d.lastAjarSayMs > 20000) { d.lastAjarSayMs = now; audioSay(GS_DOOR_AJAR); }
      if (!d.alarmSent) {
        d.alarmSent = true;
        JsonDocument j;
        j["kind"] = "door_alarm";
        j["door"] = d.no == 1 ? "sach" : "sach2";
        j["open_s"] = (now - d.openSinceMs) / 1000;
        hubQueue(j);
        Serial.printf("[cua %u] CANH BAO cua mo qua lau\n", d.no);
      }
    }
  }
  // quét đầu đọc lần lượt
  if (now - lastPoll >= 60) {
    lastPoll = now;
    pollIdx = (pollIdx + 1) % su.doors;
    Door &d = doors[pollIdx];
    if (d.hasReader && d.rfid->PICC_IsNewCardPresent() && d.rfid->PICC_ReadCardSerial()) {
      String uid;
      for (byte i = 0; i < d.rfid->uid.size; i++) { char h[3]; snprintf(h, sizeof(h), "%02X", d.rfid->uid.uidByte[i]); uid += h; }
      d.rfid->PICC_HaltA();
      if (!(uid == d.lastUid && now - d.lastTapMs < 2000)) {
        d.lastUid = uid;
        d.lastTapMs = now;
        String why;
        doorTap(d, uid, why, false);
      }
    }
  }
  // LED + còi
  digitalWrite(PIN_LED_GREEN, anyOpen);
  bool red = redUntil && (int32_t)(redUntil - now) > 0;
  digitalWrite(PIN_LED_RED, red);
  bool denyBeep = red && beepPattern && now - beepPattern < 700 && ((now - beepPattern) / 150) % 2 == 0;
  digitalWrite(PIN_BUZZER, denyBeep || (beepUntil && (int32_t)(beepUntil - now) > 0));
}

// --------------------------------------------------------- OLED + telemetry ----
static const char STALL_CH[] = {'-', '~', 'D', 'X'};
static void updateOled(uint32_t now) {
  static uint32_t last = 0;
  if (!oled.ok() || now - last < 300) return;
  last = now;
  oled.clear();
  char b[48];
  int on = 0, all = 0;
  for (auto &n : nodes) if (n.used) { all++; if (n.online(now)) on++; }
  snprintf(b, sizeof(b), "P%u %s N%d/%d Q%u", su.room, !hubOk ? "--" : hub.connected() ? "HUB" : "...", on, all,
           (unsigned)min<size_t>(hubQueued(), 999));
  oled.text(0, 0, b);
  // 2 dòng trạng thái ô: 1 ký tự mỗi ô (- chờ, ~ đang tắm, D đạt, X không đạt, ? mất kết nối, . chưa có)
  for (int row = 0; row < 2; row++) {
    char line[22];
    int k = snprintf(line, sizeof(line), "%02d ", row * 15 + 1);
    for (int i = row * 15 + 1; i <= row * 15 + 15 && k < 21; i++) {
      Node &n = nodes[i];
      line[k++] = !n.used || n.role != ROLE_STALL ? '.' : !n.online(now) ? '?' : n.st.state < 4 ? STALL_CH[n.st.state] : '-';
    }
    line[k] = 0;
    oled.text(0, 8 + row * 8, line);
  }
  // dòng cuối: xà phòng + cửa
  String s = "XP:";
  bool anyStation = false;
  for (auto &n : nodes)
    if (n.used && n.role == ROLE_SOAP) {
      anyStation = true;
      s += !n.online(now) ? "?" : (n.st.flags & F_LEVEL_LOW) ? "HET" : (n.st.flags & F_PUMPING) ? "PHUN" : "OK";
      break;
    }
  if (!anyStation) s += "-";
  if (soapWaived(now) && soapRequired >= 0.5f) s += "*";
  for (uint8_t i = 0; i < su.doors; i++) {
    Door &d = doors[i];
    bool unl = d.mode == 1 || d.openUntil;
    s += " C" + String(d.no) + (d.mode == 2 ? ":KHOA" : unl ? ":MO" : d.reedOpen ? ":HO" : ":DONG");
  }
  oled.text(0, 24, s.c_str());
  oled.show();
}

static void addTelemetry(JsonObject t) {
  uint32_t now = millis();
  t["room"] = su.room;
  t["target_l"] = r1(targetL);
  t["queued_events"] = hubQueued();
  t["soap_waived"] = soapWaived(now);
  JsonObject c = t["cfg"].to<JsonObject>();
  for (auto &it : CFG_ITEMS) c[it.key] = r1(*it.var);
  c["doors"] = su.doors;
  static const char *ST[] = {"cho", "dang_tam", "dat", "khong_dat"};
  static const char *SP[] = {"cho", "cho_nguoi", "dang_phun"};
  for (auto &n : nodes) {
    if (!n.used) continue;
    bool on = n.online(now);
    if (n.role == ROLE_STALL) {
      String px = "o" + String(n.id) + "_";
      t[px + "online"] = on;
      t[px + "state"] = on && n.hasStatus && n.st.state < 4 ? ST[n.st.state] : "mat_ket_noi";
      t[px + "present"] = (n.st.flags & F_PRESENT) != 0;
      t[px + "flowing"] = (n.st.flags & F_FLOWING) != 0;
      t[px + "water_l"] = n.st.water_dl / 10.0f;
      t[px + "flow_lpm"] = n.st.flow_clpm / 100.0f;
      t[px + "fails"] = n.st.fails;
      t[px + "passes"] = n.st.count;
      t[px + "card"] = n.st.uid;
      t[px + "soap"] = (n.st.flags & F_SOAP_OK) != 0;
      t[px + "group"] = n.group;
      t[px + "radar_high"] = (n.st.setupFlags & SF_RADAR_HIGH) != 0;
      t[px + "ppl"] = n.st.ppl_x10 / 10.0f;
      addRadarTele(t, px, n.st);
    } else {
      String px = "xp" + String(n.id) + "_";
      t[px + "online"] = on;
      t[px + "state"] = on && n.hasStatus && n.st.state < 3 ? SP[n.st.state] : "mat_ket_noi";
      t[px + "level_low"] = (n.st.flags & F_LEVEL_LOW) != 0;
      t[px + "sprays"] = n.st.count;
      t[px + "radar_high"] = (n.st.setupFlags & SF_RADAR_HIGH) != 0;
      t[px + "level_gnd_low"] = (n.st.setupFlags & SF_LEVEL_GND_LOW) != 0;
      addRadarTele(t, px, n.st);
    }
  }
  for (uint8_t i = 0; i < su.doors; i++) {
    Door &d = doors[i];
    String px = "d" + String(d.no) + "_";
    t[px + "mode"] = DOOR_MODE[d.mode];
    t[px + "unlocked"] = d.mode == 1 || d.openUntil != 0;
    t[px + "open"] = d.reedOpen;
    t[px + "reader"] = d.hasReader;
  }
}

// ------------------------------------------------------------------ lệnh ----
static bool applyConfig(JsonObject p, String &msg) {
  for (auto &it : CFG_ITEMS) {   // kiểm tra hết trước, sai một mục thì không đổi gì
    if (p[it.key].isNull()) continue;
    float v = p[it.key] | -1.0f;
    if (v < it.lo || v > it.hi) { msg = String(it.key) + ": " + String(it.lo, 1) + "-" + String(it.hi, 0); return false; }
  }
  bool nodeChanged = false;
  for (auto &it : CFG_ITEMS) {
    if (p[it.key].isNull()) continue;
    float v = p[it.key].as<float>();
    if (v != *it.var && it.node) nodeChanged = true;
    *it.var = v;
    prefs.putFloat(it.pref, v);
  }
  if (nodeChanged) { cfgVer = cfgVer == 255 ? 1 : cfgVer + 1; prefs.putUChar("cfgver", cfgVer); }
  audioSetVolume((uint8_t)volumePct);
  pushNow = true;
  return true;
}

static bool onCommand(const String &cmd, JsonObject p, String &msg) {
  if (cmd == "shower_config") return applyConfig(p, msg);
  if (cmd == "shower_target") {
    JsonDocument d;
    d["target_l"] = p["liters"] | 0.0f;
    return applyConfig(d.as<JsonObject>(), msg);
  }
  if (cmd == "shower_reset") { sendCmd(ROLE_STALL, p["stall"] | 0, CMD_RESET, 0); return true; }
  if (cmd == "node_setup") return nodeSetup(p, msg);
  if (cmd == "soap_prime") { sendCmd(ROLE_SOAP, p["station"] | 0, CMD_PRIME, p["s"] | 5); return true; }
  int dn = p["door"] | 1;
  if (dn < 1 || dn > su.doors) { if (cmd.startsWith("door") || cmd == "shower_door") { msg = "khong co cua " + String(dn); return false; } }
  Door &d = doors[constrain(dn, 1, 2) - 1];
  if (cmd == "shower_door") {
    String uid = p["uid"] | "";
    uid.toUpperCase();
    if (uid.length() < 4 || uid.length() > 20) { msg = "uid khong hop le"; return false; }
    String why;
    msg = doorTap(d, uid, why, true) ? "Mo cua" : "Tu choi: " + why;
    return true;
  }
  if (cmd == "door_open") { doorUnlock(d, doorOpenS); return true; }
  if (cmd == "door_mode") {
    String m = p["mode"] | "";
    int v = m == "auto" ? 0 : m == "open" ? 1 : m == "locked" ? 2 : -1;
    if (v < 0) { msg = "mode: auto|open|locked"; return false; }
    d.mode = v;
    prefs.putUChar(dn == 1 ? "door1mode" : "door2mode", v);
    pushNow = true;
    return true;
  }
  if (cmd == "rgb") { hubLed(hub.cfg, p["r"] | 0, p["g"] | 0, p["b"] | 0); return true; }
  msg = "lenh khong ho tro";
  return false;
}

static void onHubMessage(const String &type, JsonDocument &d) {
  if (type != "event_ack") return;
  hubAck(d["sid"].isNull() ? d["eid"].as<String>() : d["sid"].as<String>());
}

static void printStatus() {
  uint32_t now = millis();
  Serial.printf("S3 phong %u, kenh %u, %u cua, khoa %s, fw %s | hub %s | cho gui %u\n", su.room, sl::channel(), su.doors,
                defaultKey ? "MAC DINH (hay doi!)" : "da dat", FW_VERSION,
                !hubOk ? "chua cau hinh" : hub.connected() ? "online" : "offline", (unsigned)hubQueued());
  Serial.printf("  muc %.1f L, khong nguoi %.1f s, ket thuc %.0f s | xa phong %s (%s), hieu luc %.0f s, phun %.0f/%.0f s | cua: hieu luc %.0f s, mo %.0f s, canh bao %.0f s\n",
                targetL, nopresS, sessionEndS, soapRequired >= 0.5f ? "BAT BUOC" : "khong", soapWaived(now) ? "dang mien" : "kiem tra",
                soapValidS, soapMinS, sprayS, doorValidS, doorOpenS, doorAlarmS);
  for (auto &n : nodes) {
    if (!n.used) continue;
    Serial.printf("  %s%-2u %s nhom %u %-6s the=%s nuoc %.1f L, fw %s, %s\n", n.role == ROLE_SOAP ? "xp" : "o ", n.id,
                  macStr(n.mac).c_str(), n.group, n.online(now) ? "online" : "OFF", n.st.uid[0] ? n.st.uid : "-",
                  n.st.water_dl / 10.0f, n.fw, n.role == ROLE_SOAP ? ((n.st.flags & F_LEVEL_LOW) ? "BINH SAP HET" : "binh ok") : "");
  }
}

static void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { if (line.length() < 80) line += c; continue; }
    line.trim();
    if (!line.length()) continue;
    String cmd = line, arg;
    int s1 = line.indexOf(' ');
    if (s1 > 0) { cmd = line.substring(0, s1); arg = line.substring(s1 + 1); arg.trim(); }
    cmd.toLowerCase();
    bool restart = false;
    if (cmd == "khoa") {
      if (arg.length() >= 8 && arg.length() <= 63) { prefs.putString("key", arg); restart = true; }
      else Serial.println("Khoa phong 8-63 ky tu, nap GIONG HET vao moi node C3 cua phong");
    } else if (cmd == "phong" && arg.toInt() >= 1 && arg.toInt() <= 255) { prefs.putUChar("room", arg.toInt()); restart = true; }
    else if (cmd == "kenh" && arg.toInt() >= 1 && arg.toInt() <= 13) { prefs.putUChar("ch", arg.toInt()); restart = true; }
    else if (cmd == "socua" && (arg == "1" || arg == "2")) { prefs.putUChar("doors", arg.toInt()); restart = true; }
    else if (cmd == "rele" && (arg == "1" || arg == "0")) { prefs.putBool("relayHigh", arg == "1"); restart = true; }
    else if (cmd == "khoidong") restart = true;
    else if (cmd == "cua") {
      int s2 = arg.indexOf(' ');
      String uid = s2 > 0 ? arg.substring(0, s2) : arg;
      int dn = s2 > 0 ? arg.substring(s2 + 1).toInt() : 1;
      uid.toUpperCase();
      String why;
      if (uid.length() >= 4 && uid.length() <= 20 && dn >= 1 && dn <= su.doors) doorTap(doors[dn - 1], uid, why, true);
      else Serial.println("Dung: cua <uid> [1|2]");
    } else if (cmd == "xp") {
      arg.toUpperCase();
      if (arg.length() >= 4 && arg.length() <= 20) { soapAdd(arg.c_str(), millis()); Serial.printf("Da ghi the %s da phun xa phong\n", arg.c_str()); }
    } else if (cmd == "play") {
      int s2 = arg.indexOf(' ');
      int snd = (s2 > 0 ? arg.substring(0, s2) : arg).toInt();
      int stall = s2 > 0 ? arg.substring(s2 + 1).toInt() : 0;
      if (snd >= 0 && snd < GS_COUNT) audioSay((GwSound)snd, stall);
    } else if (cmd != "status" && cmd != "nodes") {
      Serial.println("Lenh: status | khoa <chuoi> | phong <n> | kenh <1-13> | socua 1|2 | rele 1|0 | cua <uid> [1|2]"
                     " | xp <uid> | play <0-11> [o] | khoidong");
    }
    if (restart) { Serial.println("Da luu, khoi dong lai..."); delay(300); ESP.restart(); }
    printStatus();
    line = "";
  }
}

static void updateLed(uint32_t now) {
  static uint32_t keyv = 0xFFFFFFFF;
  if (!hubOk) return;
  bool anyFail = false, anyShower = false, anyOff = false;
  for (auto &n : nodes) {
    if (!n.used) continue;
    if (!n.online(now)) anyOff = true;
    else if (n.role == ROLE_STALL) { anyFail |= n.st.state == 3; anyShower |= n.st.state == 1; }
  }
  uint8_t r = 4, g = 4, b = 4;
  if (anyFail) { r = 40; g = 0; b = 0; }
  else if (anyOff) { r = 30; g = 15; b = 0; }
  else if (anyShower) { r = 0; g = 10; b = 40; }
  uint32_t k = (r << 16) | (g << 8) | b;
  if (k != keyv) { keyv = k; hubLed(hub.cfg, r, g, b); }
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(200);
  Serial.println("\n=== He thong tam - bo trung tam S3 (ESP32 Hub) ===");
  cmdId = esp_random(); setupId = esp_random();   // sau khi khởi động lại, mã lệnh không trùng mã node vừa nhận
  snprintf(bootId, sizeof(bootId), "%08lx", (unsigned long)esp_random());
  prefs.begin("showergw", false);
  su.room = prefs.getUChar("room", 1);
  su.channel = prefs.getUChar("ch", 1);
  su.doors = prefs.getUChar("doors", 1) == 2 ? 2 : 1;
  su.key = prefs.getString("key", su.key);
  defaultKey = !prefs.isKey("key");
  su.relayHigh = prefs.getBool("relayHigh", RELAY_ACTIVE_HIGH_DEFAULT);
  for (auto &it : CFG_ITEMS) *it.var = prefs.getFloat(it.pref, *it.var);
  cfgVer = prefs.getUChar("cfgver", 1);
  deriveKey(su.key.c_str(), key);

  audioBegin();
  audioSetVolume((uint8_t)volumePct);
  Serial.printf("[oled] %s\n", oled.begin(OLED_SDA_PIN, OLED_SCL_PIN, OLED_ADDR) ? "OK" : "khong tim thay");
  fsqBegin();
  doorsBegin();

  hubOk = hub.begin(FW_NAME, FW_VERSION);   // đặt WiFi ở chế độ STA, nối router
  if (!hubOk) {
    Serial.printf("[hub] Chua co cau hinh WiFi/server: chay doc lap o kenh %u\n", su.channel);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    setChannel(su.channel);
  } else {
    hub.interval = 3000;
    hub.onTelemetry(addTelemetry);
    hub.onMessage(onHubMessage);
    hub.onCommand(onCommand);
    configTime(0, 0, "pool.ntp.org", "time.google.com");
  }
  Serial.printf("[link] ESP-NOW %s, MAC %s\n", begin() ? "OK" : "LOI", WiFi.macAddress().c_str());
  if (defaultKey) Serial.println("!!! Dang dung KHOA PHONG MAC DINH. Go: khoa <chuoi>, roi nap cung khoa cho moi node C3");
  printStatus();
}

void loop() {
  static uint32_t lastPush = 0;
  uint32_t now = millis();
  handleSerial();
  nodesLoop(now);
  doorsLoop(now);
  updateOled(now);
  updateLed(now);
  if (hubOk) {
    hub.loop();
    if (pushNow && hub.connected() && now - lastPush > 1000) { pushNow = false; lastPush = now; hub.sendTelemetry(); }
    hubFlush(now);
  }
}
