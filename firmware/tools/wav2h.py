#!/usr/bin/env python3
"""
Chuyển các file WAV thông báo thành shower_sounds.h cho demo 04_shower_control.
Yêu cầu WAV PCM 16-bit mono (khuyên 16000 Hz). Ví dụ đổi định dạng bằng ffmpeg:
    ffmpeg -i ghi_am.m4a -ar 16000 -ac 1 -c:a pcm_s16le fail.wav

Cách dùng:
    python3 firmware/tools/wav2h.py start.wav pass.wav fail.wav [demo ...]
(ghi đè firmware/demos/<demo>/shower_sounds.h, mặc định cả 04_shower_control và
 05_shower_button, rồi chạy lại build.py)
"""
import os, sys, wave

NAMES = ["SND_START_WAV", "SND_PASS_WAV", "SND_FAIL_WAV"]
DEMOS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "demos")

if len(sys.argv) < 4:
    sys.exit(__doc__)
lines = ["// Sinh tự động bởi firmware/tools/wav2h.py: start / pass / fail (WAV PCM 16-bit mono, giọng Google TTS tiếng Việt)",
         "#pragma once", "#include <Arduino.h>", ""]
for name, path in zip(NAMES, sys.argv[1:4]):
    with wave.open(path) as w:
        if w.getsampwidth() != 2 or w.getnchannels() != 1:
            sys.exit(f"{path}: cần WAV PCM 16-bit mono")
        print(f"{path}: {w.getframerate()} Hz, {w.getnframes() / w.getframerate():.1f} s")
    data = open(path, "rb").read()
    lines.append(f"alignas(4) static const uint8_t {name}[] PROGMEM = {{")
    for i in range(0, len(data), 24):
        lines.append("  " + ",".join(str(b) for b in data[i:i + 24]) + ",")
    lines.append("};")
    lines.append("")
for demo in sys.argv[4:] or ["04_shower_control", "05_shower_button"]:
    out = os.path.join(DEMOS, demo, "shower_sounds.h")
    open(out, "w").write("\n".join(lines))
    print("Đã ghi", os.path.normpath(out))
