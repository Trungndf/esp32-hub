#pragma once
#include <Arduino.h>
// Thứ tự phải khớp PHRASES trong firmware/tools/google_tts_gateway.py
enum GwSound : uint8_t {
  GS_PASS, GS_FAIL, GS_CARD_OK, GS_CARD_NEED, GS_NO_SOAP, GS_SOAP_READY, GS_SOAP_OK, GS_SOAP_SHORT, GS_SOAP_LOW,
  GS_DOOR_OK, GS_DOOR_DENY, GS_DOOR_AJAR, GS_COUNT
};
void audioBegin();
void audioSetVolume(uint8_t percent);
// stall 1..30: đọc "Ô tắm số N" trước câu thông báo
bool audioSay(GwSound s, uint8_t stall = 0);
