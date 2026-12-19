#pragma once
#include <Arduino.h>
// Thứ tự phải khớp PHRASES trong firmware/tools/google_tts_gateway.py
enum GwSound : uint8_t {
  GS_PASS, GS_FAIL, GS_SOAP_OK, GS_SOAP_LOW, GS_GROUP_OPEN, GS_GROUP_HOLD, GS_GROUP_SHORT, GS_GROUP_NEXT,
  GS_DOOR_AJAR, GS_COUNT
};
void audioBegin();
void audioSetVolume(uint8_t percent);
// stall 1..30: đọc "Ô tắm số N" trước câu thông báo
bool audioSay(GwSound s, uint8_t stall = 0);
