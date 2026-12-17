// Loa trung tâm: giải nén IMA-ADPCM (nhúng trong firmware) và phát qua I2S tới MAX98357A.
// Driver I2S "legacy" để chạy được trên cả core ESP32 Arduino 2.0.x và 3.x.
// Đổi câu đọc: firmware/tools/google_tts_gateway.py sinh lại gateway_sounds.h.
#include "gateway_audio.h"
#include "gateway_config.h"
#include "gateway_sounds.h"
#include <driver/i2s.h>

static QueueHandle_t q = nullptr;
static const i2s_port_t PORT = I2S_NUM_0;
static volatile uint8_t volume = 80;

static const int16_t STEP[89] = {
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
  107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
  876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
  5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
  27086, 29794, 32767};
static const int8_t IDX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

// Ghi mẫu mono ra 2 kênh (L=R)
static void writeMono(const int16_t *s, size_t n) {
  int16_t buf[256];
  while (n) {
    size_t c = min<size_t>(n, 128);
    for (size_t i = 0; i < c; i++) buf[2 * i] = buf[2 * i + 1] = (int32_t)s[i] * volume / 100;
    size_t w;
    i2s_write(PORT, buf, c * 4, &w, portMAX_DELAY);
    s += c; n -= c;
  }
}

static void playAdpcm(const uint8_t *d, uint32_t len) {
  if (len < 12 || memcmp(d, "ADP1", 4)) return;
  uint32_t rate = rd32(d + 4), n = rd32(d + 8);
  i2s_set_clk(PORT, rate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_STEREO);
  const uint8_t *p = d + 12, *end = d + len;
  int32_t pred = 0;
  int idx = 0;
  int16_t out[128];
  size_t k = 0;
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
    if (k == 128) { writeMono(out, k); k = 0; }
  }
  if (k) writeMono(out, k);
}

struct Item { uint8_t sound, stall; };

static void task(void *) {
  Item it;
  static const int16_t z[128] = {0};
  for (;;) {
    if (xQueueReceive(q, &it, portMAX_DELAY) != pdTRUE) continue;
    if (it.stall >= 1 && it.stall <= GW_STALL_SOUNDS) playAdpcm(GW_STALL_SND[it.stall - 1], GW_STALL_LEN[it.stall - 1]);
    if (it.sound < GS_COUNT) playAdpcm(GW_PHRASE_SND[it.sound], GW_PHRASE_LEN[it.sound]);
    for (int i = 0; i < 8; i++) writeMono(z, 128);   // đệm im lặng chống tiếng "bụp"
    i2s_zero_dma_buffer(PORT);
  }
}

void audioSetVolume(uint8_t percent) { volume = min<uint8_t>(percent, 100); }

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
  bool ok = i2s_driver_install(PORT, &c, 0, nullptr) == ESP_OK && i2s_set_pin(PORT, &p) == ESP_OK;
  Serial.printf("[audio] I2S %s\n", ok ? "OK" : "LOI");
  if (!ok) return;
  q = xQueueCreate(16, sizeof(Item));
  xTaskCreatePinnedToCore(task, "audio", 4096, nullptr, 1, nullptr, 0);
}

bool audioSay(GwSound s, uint8_t stall) {
  Item it{(uint8_t)s, stall};
  return q && xQueueSend(q, &it, 0) == pdTRUE;
}
