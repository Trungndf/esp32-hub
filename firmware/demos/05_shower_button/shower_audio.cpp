// Phát câu thông báo (WAV PCM 16-bit nhúng trong firmware) qua I2S tới MAX98357A.
// Dùng driver I2S "legacy" để chạy được trên cả core ESP32 Arduino 2.0.x và 3.x.
// Thay giọng đọc: chạy firmware/tools/wav2h.py để sinh lại shower_sounds.h.
#include "shower_audio.h"
#include "shower_config.h"
#include "shower_sounds.h"
#include <driver/i2s.h>

static QueueHandle_t q = nullptr;
static bool i2sOk = false;
static const i2s_port_t PORT = I2S_NUM_0;

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }

// Ghi mẫu mono ra 2 kênh (L=R) để MAX98357A phát đúng âm lượng ở mọi chế độ chân SD
static void writeMono(const int16_t *s, size_t n) {
  int16_t buf[256];
  while (n) {
    size_t c = min<size_t>(n, 128);
    for (size_t i = 0; i < c; i++) {
      int16_t v = (int32_t)s[i] * AUDIO_VOLUME_PERCENT / 100;
      buf[2 * i] = buf[2 * i + 1] = v;
    }
    size_t w;
    i2s_write(PORT, buf, c * 4, &w, portMAX_DELAY);
    s += c; n -= c;
  }
}

static bool playWav(const uint8_t *w, size_t len) {
  if (len < 44 || memcmp(w, "RIFF", 4) || memcmp(w + 8, "WAVE", 4)) return false;
  uint32_t rate = 0; uint16_t ch = 0, bits = 0, fmt = 0;
  size_t pos = 12;
  while (pos + 8 <= len) {
    uint32_t cl = rd32(w + pos + 4);
    const uint8_t *d = w + pos + 8;
    if (!memcmp(w + pos, "fmt ", 4)) { fmt = rd16(d); ch = rd16(d + 2); rate = rd32(d + 4); bits = rd16(d + 14); }
    else if (!memcmp(w + pos, "data", 4)) {
      if (fmt != 1 || bits != 16 || ch != 1) return false;
      cl = min<uint32_t>(cl, len - (pos + 8));
      i2s_set_clk(PORT, rate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_STEREO);
      writeMono((const int16_t *)d, cl / 2);
      return true;
    }
    pos += 8 + cl + (cl & 1);
  }
  return false;
}

static void playBeeps(SoundId id) {
  struct B { uint16_t hz, ms; };
  static const B st[] = {{1000, 150}}, ps[] = {{880, 150}, {0, 60}, {1320, 300}},
                 fl[] = {{400, 300}, {0, 120}, {400, 300}, {0, 120}, {400, 300}};
  bool shortBeep = id == SND_START || id == SND_CARD_OK;
  const B *s = shortBeep ? st : id == SND_PASS ? ps : fl;
  size_t n = shortBeep ? 1 : id == SND_PASS ? 3 : 5;
  const uint32_t rate = 16000;
  i2s_set_clk(PORT, rate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_STEREO);
  int16_t buf[128];
  for (size_t b = 0; b < n; b++) {
    uint32_t total = rate * s[b].ms / 1000, ph = 0, per = s[b].hz ? rate / s[b].hz : 0;
    while (total) {
      size_t c = min<uint32_t>(total, 128);
      for (size_t i = 0; i < c; i++) buf[i] = per ? ((ph++ % per) < per / 2 ? 8000 : -8000) : 0;
      writeMono(buf, c);
      total -= c;
    }
  }
}

struct Item { SoundId id; uint8_t stall; };

static void task(void *) {
  Item it;
  for (;;) {
    if (xQueueReceive(q, &it, portMAX_DELAY) != pdTRUE) continue;
    SoundId id = it.id;
#if SND_STALL_COUNT > 0
    if (it.stall >= 1 && it.stall <= SND_STALL_COUNT) playWav(SND_STALL_WAV[it.stall - 1], SND_STALL_LEN[it.stall - 1]);
#endif
    const uint8_t *w = nullptr;
    size_t l = 0;
    switch (id) {
      case SND_START: w = SND_START_WAV; l = sizeof(SND_START_WAV); break;
      case SND_PASS:  w = SND_PASS_WAV;  l = sizeof(SND_PASS_WAV);  break;
      case SND_FAIL:  w = SND_FAIL_WAV;  l = sizeof(SND_FAIL_WAV);  break;
#ifdef HAS_SND_CARD_OK
      case SND_CARD_OK: w = SND_CARD_OK_WAV; l = sizeof(SND_CARD_OK_WAV); break;
#endif
#ifdef HAS_SND_CARD_NEED
      case SND_CARD_NEED: w = SND_CARD_NEED_WAV; l = sizeof(SND_CARD_NEED_WAV); break;
#endif
      default: break;
    }
    if (!w || !playWav(w, l)) playBeeps(id);
    static const int16_t z[128] = {0};
    for (int i = 0; i < 8; i++) writeMono(z, 128);   // đệm im lặng chống tiếng "bụp"
    i2s_zero_dma_buffer(PORT);
  }
}

void audioBegin() {
  i2s_config_t c = {};
  c.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  c.sample_rate = 16000;
  c.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  c.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  c.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  c.dma_buf_count = 8;
  c.dma_buf_len = 256;
  c.tx_desc_auto_clear = true;
  i2s_pin_config_t p = {};
  p.mck_io_num = I2S_PIN_NO_CHANGE;
  p.bck_io_num = I2S_BCLK_PIN;
  p.ws_io_num = I2S_LRC_PIN;
  p.data_out_num = I2S_DIN_PIN;
  p.data_in_num = I2S_PIN_NO_CHANGE;
  i2sOk = i2s_driver_install(PORT, &c, 0, nullptr) == ESP_OK && i2s_set_pin(PORT, &p) == ESP_OK;
  Serial.printf("[audio] I2S %s\n", i2sOk ? "OK" : "LOI");
  if (!i2sOk) return;
  q = xQueueCreate(12, sizeof(Item));
  xTaskCreatePinnedToCore(task, "audio", 4096, nullptr, 1, nullptr, 0);
}

bool audioPlay(SoundId id, uint8_t stall) {
  Item it{id, stall};
  return q && xQueueSend(q, &it, 0) == pdTRUE;
}
