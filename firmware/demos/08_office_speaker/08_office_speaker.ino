/*
 * Demo 08 – Loa thông báo văn phòng (ESP32-S3 N16R8)
 *
 *  - Nối WiFi thẳng lên ESP32 Hub (WebSocket, cấu hình ghi lúc nạp trên trang "Nạp firmware").
 *  - Hub soạn câu thông báo (giọng Google tiếng Việt), nén IMA-ADPCM 24 kHz. Lệnh "spk_play" cho biết mã câu (sha);
 *    loa tìm trong bộ đệm flash (LittleFS ~10 MB), chưa có thì tải qua HTTP(S) từ Hub rồi lưu lại.
 *  - Phát qua DAC I2S PCM5102A ra amply mono và một loa nén 20 W (xem docs/loa_van_phong.md).
 *  - Trước thông báo có tiếng chuông "tinh tong" (tắt được), bật nguồn amply qua relay, mở XSMT; xong thì tắt tiếng.
 *  - Lịch phát, giờ im lặng, câu theo sự kiện khu tắm: Hub quyết định. Loa chỉ phát những gì Hub gửi.
 *
 * Lệnh từ Hub: spk_play {sha, bytes, url, chime, repeat}, spk_stop, spk_test, spk_config {volume, chime, amp_warm_ms, amp_hold_s}
 * Serial (115200): trangthai | vol <0-100> | thu | xoadem
 */
#include <HubClient.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <driver/i2s.h>
#include <time.h>
#include <vector>
#include "speaker_config.h"

#define FW_NAME "office-speaker"
#define FW_VERSION "1.0.0"

HubClient hub;
bool hubOk = false;
Preferences prefs;
bool fsOk = false;
SemaphoreHandle_t fsMux;

volatile uint8_t volumePct = DEF_VOLUME;
volatile bool chimeOn = DEF_CHIME;
volatile uint16_t ampWarmMs = DEF_AMP_WARM_MS, ampHoldS = DEF_AMP_HOLD_S;

struct Job { char sha[17]; uint32_t bytes; char url[48]; bool chime; uint8_t repeat; bool test; };
QueueHandle_t jobs;
volatile bool abortPlay = false;
enum State : uint8_t { ST_IDLE, ST_DOWNLOAD, ST_PLAY };
volatile State state = ST_IDLE;
volatile bool ampOn = false;
volatile uint32_t ampOffAt = 0;
volatile uint32_t plays = 0, fails = 0, cacheHits = 0, downloads = 0;
char lastSha[17] = "", lastErr[48] = "";
static const i2s_port_t PORT = I2S_NUM_0;
bool i2sOk = false;

static void setErr(const char *e) { strlcpy(lastErr, e, sizeof(lastErr)); Serial.printf("[loa] LOI: %s\n", e); }

// ------------------------------------------------------------------ âm thanh ----
static int32_t gainQ15() { uint32_t v = volumePct; return (int32_t)(v * v * 32768 / 10000); }   // cong bình phương: nghe đều tay hơn

// Lọc thông cao bậc 1 (HPF_HZ): loa nén không chịu được tần số thấp hơn ~250 Hz, cắt bớt để loa không rè/hỏng
static float hpA = 1.0f, hpX = 0, hpY = 0;
static void setRate(uint32_t rate) {
  i2s_set_clk(PORT, rate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_STEREO);
  hpA = HPF_HZ > 0 ? 1.0f / (1.0f + 2 * PI * HPF_HZ / rate) : 1.0f;
}
static void hpReset() { hpX = hpY = 0; }

// Ghi mẫu mono ra 2 kênh (PCM5102 stereo, amply có thể chạy 2 kênh cho 2 dãy loa). Trả false nếu bị dừng.
static bool writeMono(const int16_t *s, size_t n) {
  int16_t buf[256];
  int32_t g = gainQ15();
  while (n) {
    if (abortPlay) return false;
    size_t c = min<size_t>(n, 128);
    for (size_t i = 0; i < c; i++) {
      float x = s[i];
      if (HPF_HZ > 0) { hpY = hpA * (hpY + x - hpX); hpX = x; x = hpY; }
      int32_t v = ((int32_t)x * g) >> 15;
      buf[2 * i] = buf[2 * i + 1] = (int16_t)constrain(v, -32768, 32767);
    }
    size_t w;
    i2s_write(PORT, buf, c * 4, &w, portMAX_DELAY);
    s += c; n -= c;
  }
  return true;
}

static void silence(uint32_t ms, uint32_t rate) {
  static const int16_t z[128] = {0};
  uint32_t n = rate * ms / 1000;
  while (n && !abortPlay) { uint32_t c = min<uint32_t>(n, 128); writeMono(z, c); n -= c; }
}

static const int16_t STEP[89] = {
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
  107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
  876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
  5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
  27086, 29794, 32767};
static const int8_t IDX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static uint32_t clipRate(const uint8_t *d) { return rd32(d + 4); }

static bool playAdpcm(const uint8_t *d, uint32_t len) {
  if (len < 12 || memcmp(d, "ADP1", 4)) return false;
  uint32_t rate = rd32(d + 4), n = rd32(d + 8);
  if (rate < 8000 || rate > 48000) return false;
  setRate(rate);
  const uint8_t *p = d + 12, *end = d + len;
  int32_t pred = 0; int idx = 0;
  int16_t out[128]; size_t k = 0;
  for (uint32_t i = 0; i < n && p < end; i++) {
    uint8_t code = (i & 1) ? (*p++ >> 4) : (*p & 0x0F);
    int32_t step = STEP[idx], diff = step >> 3;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    pred += (code & 8) ? -diff : diff;
    if (pred > 32767) pred = 32767; else if (pred < -32768) pred = -32768;
    idx += IDX[code & 7];
    if (idx < 0) idx = 0; else if (idx > 88) idx = 88;
    out[k++] = pred;
    if (k == 128) { if (!writeMono(out, k)) return false; k = 0; }
  }
  if (k) writeMono(out, k);
  return !abortPlay;
}

// Âm sắc chuông: tần số cơ bản + họa âm, tắt dần theo hàm mũ
static void tone(float f, uint32_t ms, float amp, float decay, uint32_t rate) {
  int16_t out[128]; size_t k = 0;
  uint32_t n = rate * ms / 1000;
  float w = 2 * PI * f / rate, e = 1.0f, de = expf(-decay / rate);
  for (uint32_t i = 0; i < n; i++) {
    float a = amp * e * (i < rate / 200 ? i / (rate / 200.0f) : 1.0f);   // 5 ms vào nhẹ, không "tách"
    out[k++] = (int16_t)(32767 * a * (sinf(w * i) + 0.35f * sinf(2 * w * i) + 0.12f * sinf(3 * w * i)) / 1.47f);
    e *= de;
    if (k == 128) { if (!writeMono(out, k)) return; k = 0; }
  }
  if (k) writeMono(out, k);
}

static void playChime(uint32_t rate) {
  setRate(rate);
  tone(784.0f, 650, 0.55f, 4.0f, rate);    // "tinh" (Sol)
  tone(659.3f, 1000, 0.55f, 3.0f, rate);   // "tong" (Mi)
  silence(250, rate);
}

static void playTest() {
  const uint32_t rate = 24000;
  playChime(rate);
  const float f[] = {400, 700, 1200, 2000, 3500};   // trầm -> cao, nằm trong dải loa nén (từ ~250 Hz)
  for (float x : f) { tone(x, 350, 0.45f, 1.5f, rate); silence(120, rate); }
}

// ------------------------------------------------------------------ amply ----
static void ampSet(bool on) {
  digitalWrite(PIN_AMP, on == AMP_ACTIVE_HIGH ? HIGH : LOW);
  if (on != ampOn) Serial.printf("[loa] amply %s\n", on ? "BAT" : "TAT");
  ampOn = on;
}
static void outputOn() {
  ampOffAt = 0;
  if (!ampOn) { ampSet(true); vTaskDelay(pdMS_TO_TICKS(ampWarmMs)); }
  i2s_zero_dma_buffer(PORT);
  hpReset();
  digitalWrite(PIN_MUTE, HIGH);
  vTaskDelay(pdMS_TO_TICKS(30));
}
static void outputOff() {
  silence(120, 24000);
  i2s_zero_dma_buffer(PORT);
  vTaskDelay(pdMS_TO_TICKS(40));
  digitalWrite(PIN_MUTE, LOW);
  ampOffAt = millis() + (uint32_t)ampHoldS * 1000;
  if (!ampOffAt) ampOffAt = 1;
}

// ------------------------------------------------------------------ bộ đệm flash ----
static String cachePath(const char *sha) { return String("/c/") + sha + ".adp"; }

static void cacheMakeRoom(uint32_t need) {
  for (int guard = 0; guard < CACHE_MAX_FILES; guard++) {
    size_t freeB = LittleFS.totalBytes() - LittleFS.usedBytes();
    int n = 0; String oldest; time_t ot = 0;
    File dir = LittleFS.open("/c");
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      n++;
      time_t t = f.getLastWrite();
      if (!oldest.length() || t < ot) { ot = t; oldest = String("/c/") + f.name(); }
      f.close();
    }
    dir.close();
    if (freeB > need + 256 * 1024 && n < CACHE_MAX_FILES) return;
    if (!oldest.length()) return;
    LittleFS.remove(oldest);
  }
}

static void cacheStats(int &n, uint32_t &kb) {
  n = 0; kb = 0;
  if (!fsOk || xSemaphoreTake(fsMux, pdMS_TO_TICKS(20)) != pdTRUE) return;
  File dir = LittleFS.open("/c");
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) { n++; kb += f.size() / 1024; f.close(); }
  dir.close();
  xSemaphoreGive(fsMux);
}

static void cacheClear() {
  if (!fsOk) return;
  xSemaphoreTake(fsMux, portMAX_DELAY);
  File dir = LittleFS.open("/c");
  std::vector<String> names;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) { names.push_back(String("/c/") + f.name()); f.close(); }
  dir.close();
  for (auto &p : names) LittleFS.remove(p);
  xSemaphoreGive(fsMux);
  Serial.printf("[loa] da xoa %u cau trong bo dem\n", (unsigned)names.size());
}

// Lấy câu thông báo: bộ đệm flash, không có thì tải từ Hub. Trả bộ nhớ PSRAM (người gọi free).
static uint8_t *loadClip(const Job &j) {
  uint8_t *buf = (uint8_t *)ps_malloc(j.bytes);
  if (!buf) { setErr("thieu bo nho"); return nullptr; }
  String path = cachePath(j.sha);
  if (fsOk) {
    xSemaphoreTake(fsMux, portMAX_DELAY);
    File f = LittleFS.open(path, "r");
    bool ok = f && f.size() == j.bytes && f.read(buf, j.bytes) == j.bytes && !memcmp(buf, "ADP1", 4);
    if (f) f.close();
    if (!ok && LittleFS.exists(path)) LittleFS.remove(path);
    xSemaphoreGive(fsMux);
    if (ok) { cacheHits++; return buf; }
  }
  if (!hub.connected()) { setErr("mat ket noi Hub"); free(buf); return nullptr; }
  state = ST_DOWNLOAD;
  String url = String(hub.cfg.tls ? "https://" : "http://") + hub.cfg.host + ":" + hub.cfg.port + j.url +
               "?id=" + hub.cfg.id + "&token=" + hub.cfg.token;
  HTTPClient http;
  WiFiClientSecure sc;
  WiFiClient pc;
  bool began;
  if (hub.cfg.tls) { sc.setInsecure(); began = http.begin(sc, url); } else began = http.begin(pc, url);
  if (!began) { setErr("URL loi"); free(buf); return nullptr; }
  http.setTimeout(10000);
  int code = http.GET();
  bool ok = false;
  if (code != 200) { char e[32]; snprintf(e, sizeof(e), "tai loi HTTP %d", code); setErr(e); }
  else if ((uint32_t)http.getSize() != j.bytes) setErr("sai kich thuoc");
  else {
    WiFiClient *s = http.getStreamPtr();
    uint32_t got = 0, t0 = millis();
    while (got < j.bytes && millis() - t0 < 30000 && !abortPlay) {
      int a = s->available();
      if (a > 0) got += s->readBytes(buf + got, min<uint32_t>(a, j.bytes - got));
      else if (!s->connected()) break;
      else vTaskDelay(pdMS_TO_TICKS(2));
    }
    ok = got == j.bytes && !memcmp(buf, "ADP1", 4);
    if (!ok && !abortPlay) setErr("tai khong du");
  }
  http.end();
  if (!ok) { free(buf); return nullptr; }
  downloads++;
  if (fsOk) {
    xSemaphoreTake(fsMux, portMAX_DELAY);
    cacheMakeRoom(j.bytes);
    File f = LittleFS.open(path, "w");
    if (f) { bool w = f.write(buf, j.bytes) == j.bytes; f.close(); if (!w) LittleFS.remove(path); }
    xSemaphoreGive(fsMux);
  }
  return buf;
}

// ------------------------------------------------------------------ luồng phát ----
static void playerTask(void *) {
  Job j;
  for (;;) {
    if (xQueueReceive(jobs, &j, portMAX_DELAY) != pdTRUE) continue;
    abortPlay = false;
    lastErr[0] = 0;
    if (j.test) {
      state = ST_PLAY; outputOn(); playTest(); outputOff(); state = ST_IDLE;
      continue;
    }
    uint8_t *clip = loadClip(j);
    if (!clip) { fails++; state = ST_IDLE; continue; }
    state = ST_PLAY;
    Serial.printf("[loa] phat %s (%u byte, %u lan)\n", j.sha, (unsigned)j.bytes, j.repeat);
    outputOn();
    uint32_t rate = clipRate(clip);
    if (j.chime) playChime(rate);
    bool ok = true;
    for (uint8_t r = 0; r < j.repeat && ok; r++) {
      if (r) silence(700, rate);
      ok = playAdpcm(clip, j.bytes);
    }
    outputOff();
    free(clip);
    if (ok) { plays++; strlcpy(lastSha, j.sha, sizeof(lastSha)); } else if (abortPlay) setErr("da dung");
    state = ST_IDLE;
  }
}

static void i2sBegin() {
  i2s_config_t c = {};
  c.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  c.sample_rate = 24000;
  c.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  c.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  c.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  c.dma_buf_count = 8;
  c.dma_buf_len = 256;
  c.tx_desc_auto_clear = true;
  i2s_pin_config_t p = {};
  p.mck_io_num = I2S_PIN_NO_CHANGE;   // PCM5102: chân SCK nối GND, dùng PLL nội từ BCK
  p.bck_io_num = I2S_BCLK_PIN;
  p.ws_io_num = I2S_LRC_PIN;
  p.data_out_num = I2S_DIN_PIN;
  p.data_in_num = I2S_PIN_NO_CHANGE;
  i2sOk = i2s_driver_install(PORT, &c, 0, nullptr) == ESP_OK && i2s_set_pin(PORT, &p) == ESP_OK;
  Serial.printf("[loa] I2S (PCM5102) %s\n", i2sOk ? "OK" : "LOI");
}

// ------------------------------------------------------------------ Hub ----
static const char *stateName() { return state == ST_PLAY ? "phat" : state == ST_DOWNLOAD ? "tai" : "cho"; }

static void addTelemetry(JsonObject t) {
  int n; uint32_t kb;
  cacheStats(n, kb);
  t["spk_state"] = stateName();
  t["spk_vol"] = volumePct;
  t["spk_chime"] = (bool)chimeOn;
  t["spk_q"] = (int)uxQueueMessagesWaiting(jobs);
  t["spk_plays"] = plays;
  t["spk_fails"] = fails;
  t["spk_dl"] = downloads;
  t["spk_hits"] = cacheHits;
  t["spk_last"] = lastSha;
  t["spk_err"] = lastErr;
  t["spk_amp"] = (bool)ampOn;
  t["spk_i2s"] = i2sOk;
  t["cache_n"] = n;
  t["cache_kb"] = kb;
  if (fsOk) t["fs_free_kb"] = (uint32_t)((LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024);
}

static bool isHex16(const char *s) {
  if (!s || strlen(s) != 16) return false;
  for (int i = 0; i < 16; i++) if (!isxdigit((unsigned char)s[i])) return false;
  return true;
}

static void savePrefs() {
  prefs.putUChar("vol", volumePct);
  prefs.putBool("chime", chimeOn);
  prefs.putUShort("warm", ampWarmMs);
  prefs.putUShort("hold", ampHoldS);
}

static bool onCommand(const String &cmd, JsonObject p, String &msg) {
  if (cmd == "spk_play") {
    Job j = {};
    const char *sha = p["sha"] | "", *url = p["url"] | "";
    uint32_t bytes = p["bytes"] | 0;
    if (!isHex16(sha) || strncmp(url, "/api/speaker/clip/", 18) || strlen(url) >= sizeof(j.url)) { msg = "tham so sai"; return false; }
    if (bytes < 16 || bytes > MAX_CLIP_BYTES) { msg = "cau qua dai"; return false; }
    strlcpy(j.sha, sha, sizeof(j.sha));
    strlcpy(j.url, url, sizeof(j.url));
    j.bytes = bytes;
    j.chime = p["chime"] | (bool)chimeOn;
    j.repeat = constrain((int)(p["repeat"] | 1), 1, 3);
    if (xQueueSend(jobs, &j, 0) != pdTRUE) { msg = "hang doi day"; return false; }
    msg = "da xep hang";
    return true;
  }
  if (cmd == "spk_stop") {
    xQueueReset(jobs);
    abortPlay = true;
    msg = "da dung";
    return true;
  }
  if (cmd == "spk_test") {
    Job j = {}; j.test = true;
    if (xQueueSend(jobs, &j, 0) != pdTRUE) { msg = "hang doi day"; return false; }
    return true;
  }
  if (cmd == "spk_config") {
    if (p["volume"].is<int>()) volumePct = constrain((int)p["volume"], 0, 100);
    if (p["chime"].is<bool>()) chimeOn = p["chime"];
    if (p["amp_warm_ms"].is<int>()) ampWarmMs = constrain((int)p["amp_warm_ms"], 0, 3000);
    if (p["amp_hold_s"].is<int>()) ampHoldS = constrain((int)p["amp_hold_s"], 0, 600);
    savePrefs();
    Serial.printf("[loa] am luong %u%%, chuong %s, amply cho %u ms, giu %u s\n", volumePct, chimeOn ? "bat" : "tat", ampWarmMs, ampHoldS);
    return true;
  }
  if (cmd == "spk_clear") { cacheClear(); return true; }
  msg = "lenh khong ho tro";
  return false;
}

// ------------------------------------------------------------------ đèn, nút, Serial ----
static void ledUpdate() {
  if (!hubOk) return;
  static uint32_t t = 0;
  if (millis() - t < 100) return;
  t = millis();
  bool blink = (millis() / 250) & 1;
  if (state == ST_PLAY) hubLed(hub.cfg, 0, 30, 30);                      // phát: xanh ngọc
  else if (state == ST_DOWNLOAD) hubLed(hub.cfg, 0, 0, blink ? 40 : 0);  // đang tải: xanh dương nháy
  else if (hub.connected()) hubLed(hub.cfg, 0, 12, 0);                   // sẵn sàng: xanh lá
  else hubLed(hub.cfg, blink ? 40 : 0, 0, 0);                            // mất Hub: đỏ nháy
}

static void buttonPoll() {
  static bool last = true;
  static uint32_t t = 0;
  bool v = digitalRead(PIN_BUTTON);
  if (v != last && millis() - t > 40) {
    t = millis(); last = v;
    if (!v) { Job j = {}; j.test = true; xQueueSend(jobs, &j, 0); Serial.println("[loa] nut thu loa"); }
  }
}

static void serialPoll() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { if (line.length() < 80) line += c; continue; }
    line.trim();
    if (!line.length()) continue;
    if (line == "trangthai") {
      int n; uint32_t kb; cacheStats(n, kb);
      Serial.printf("[loa] %s | Hub %s | am luong %u%% | da phat %u, loi %u | bo dem %d cau %u KB | loi cuoi: %s\n",
                    stateName(), hub.connected() ? "OK" : "chua noi", volumePct, (unsigned)plays, (unsigned)fails, n, (unsigned)kb,
                    lastErr[0] ? lastErr : "-");
    } else if (line.startsWith("vol ")) {
      volumePct = constrain(line.substring(4).toInt(), 0, 100); savePrefs();
      Serial.printf("[loa] am luong %u%%\n", volumePct);
    } else if (line == "thu") {
      Job j = {}; j.test = true; xQueueSend(jobs, &j, 0);
    } else if (line == "xoadem") cacheClear();
    else Serial.println("Lenh: trangthai | vol <0-100> | thu | xoadem");
    line = "";
  }
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(200);
  Serial.println("\n=== Loa thong bao van phong (ESP32 Hub) ===");
  pinMode(PIN_MUTE, OUTPUT); digitalWrite(PIN_MUTE, LOW);
  pinMode(PIN_AMP, OUTPUT); ampSet(false);
  pinMode(PIN_BUTTON, INPUT_PULLUP);

  prefs.begin("officespk", false);
  volumePct = prefs.getUChar("vol", DEF_VOLUME);
  chimeOn = prefs.getBool("chime", DEF_CHIME);
  ampWarmMs = prefs.getUShort("warm", DEF_AMP_WARM_MS);
  ampHoldS = prefs.getUShort("hold", DEF_AMP_HOLD_S);

  fsMux = xSemaphoreCreateMutex();
  fsOk = LittleFS.begin(true);   // phân vùng "spiffs" ~10 MB của bảng 16MB
  if (fsOk) {
    LittleFS.mkdir("/c");
    int n; uint32_t kb; cacheStats(n, kb);
    Serial.printf("[loa] bo dem flash: %d cau, %u KB, trong %u KB\n", n, (unsigned)kb,
                  (unsigned)((LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024));
  } else Serial.println("[loa] LittleFS LOI: moi lan phat deu tai lai tu Hub");
  if (!psramFound()) Serial.println("[loa] CANH BAO: khong thay PSRAM (can ESP32-S3 N16R8)");

  i2sBegin();
  jobs = xQueueCreate(12, sizeof(Job));
  xTaskCreatePinnedToCore(playerTask, "player", 12288, nullptr, 2, nullptr, 0);

  hubOk = hub.begin(FW_NAME, FW_VERSION);
  if (!hubOk) Serial.println("[hub] Chua co cau hinh WiFi/server: nap lai tren trang 'Nap firmware'. Nut thu loa van dung duoc.");
  else {
    hub.interval = 10000;
    hub.onTelemetry(addTelemetry);
    hub.onCommand(onCommand);
    configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");   // giờ cho thời điểm ghi file bộ đệm
  }
  Serial.printf("[loa] am luong %u%%, chuong %s. Go 'thu' de thu loa.\n", volumePct, chimeOn ? "bat" : "tat");
}

void loop() {
  if (hubOk) hub.loop();
  if (ampOn && ampOffAt && (int32_t)(millis() - ampOffAt) >= 0 && state == ST_IDLE && !uxQueueMessagesWaiting(jobs)) {
    ampOffAt = 0;
    ampSet(false);
  }
  buttonPoll();
  serialPoll();
  ledUpdate();
  delay(5);
}
