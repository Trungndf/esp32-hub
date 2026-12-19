#pragma once
#include <Arduino.h>
enum SoundId : uint8_t { SND_START = 0, SND_PASS = 1, SND_FAIL = 2 };
void audioBegin();
bool audioPlay(SoundId id);
