#!/usr/bin/env python3
"""
Chuyển các file WAV thông báo thành shower_sounds.h cho demo 04_shower_control.
Yêu cầu WAV PCM 16-bit mono (khuyên 16000 Hz). Ví dụ đổi định dạng bằng ffmpeg:
    ffmpeg -i ghi_am.m4a -ar 16000 -ac 1 -c:a pcm_s16le fail.wav

Cách dùng:
    python3 firmware/tools/wav2h.py start.wav pass.wav fail.wav [demo ...] [--stalls o1.wav o2.wav ...]
                                    [--extra TEN=file.wav ...]   (sinh SND_TEN_WAV, #define HAS_SND_TEN)
(ghi đè firmware/demos/<demo>/shower_sounds.h, mặc định cả 04_shower_control và
 05_shower_button, rồi chạy lại build.py)
"""
import os, sys, wave

NAMES = ["SND_START_WAV", "SND_PASS_WAV", "SND_FAIL_WAV"]
DEMOS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "demos")

args = sys.argv[1:]
stalls, extras = [], []
if "--extra" in args:
    i = args.index("--extra")
    extras, args = [e.split("=", 1) for e in args[i + 1:]], args[:i]
if "--stalls" in args:
    i = args.index("--stalls")
    stalls, args = args[i + 1:], args[:i]
if len(args) < 3:
    sys.exit(__doc__)
lines = ["// Sinh tự động bởi firmware/tools/wav2h.py: start / pass / fail (WAV PCM 16-bit mono, giọng Google TTS tiếng Việt)",
         "#pragma once", "#include <Arduino.h>", ""]
for name, path in list(zip(NAMES, args[:3])) + [(f"SND_STALL{i + 1}_WAV", p) for i, p in enumerate(stalls)] + [(f"SND_{n.upper()}_WAV", p) for n, p in extras]:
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
# Bảng câu "Ô tắm số N" (demo 05). SND_STALL_COUNT = 0 nếu không có.
lines.append(f"#define SND_STALL_COUNT {len(stalls)}")
for n, _ in extras:
    lines.append(f"#define HAS_SND_{n.upper()} 1")
if stalls:
    lines.append("static const uint8_t *const SND_STALL_WAV[] = {" + ", ".join(f"SND_STALL{i + 1}_WAV" for i in range(len(stalls))) + "};")
    lines.append("static const size_t SND_STALL_LEN[] = {" + ", ".join(f"sizeof(SND_STALL{i + 1}_WAV)" for i in range(len(stalls))) + "};")
lines.append("")
for demo in args[3:] or ["04_shower_control", "05_shower_button"]:
    out = os.path.join(DEMOS, demo, "shower_sounds.h")
    open(out, "w").write("\n".join(lines))
    print("Đã ghi", os.path.normpath(out))
