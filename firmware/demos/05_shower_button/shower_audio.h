#pragma once
#include <Arduino.h>
enum SoundId : uint8_t { SND_START = 0, SND_PASS = 1, SND_FAIL = 2, SND_CARD_OK = 3, SND_CARD_NEED = 4 };
void audioBegin();
// stall > 0: đọc "Ô tắm số <stall>" trước câu thông báo
bool audioPlay(SoundId id, uint8_t stall = 0);
