#!/usr/bin/env python3
"""
Tạo câu thông báo giọng Google (tiếng Việt) cho bộ trung tâm S3 (demo 07_shower_gateway_s3),
nén IMA-ADPCM (4 bit/mẫu, 16 kHz, ~8 KB mỗi giây) rồi ghi firmware/demos/07_shower_gateway_s3/gateway_sounds.h.

Dùng dịch vụ đọc của Google Dịch (không chính thức, không cần API key). Cần ffmpeg trong PATH.

    python3 firmware/tools/google_tts_gateway.py              # tải các câu còn thiếu rồi sinh header
    python3 firmware/tools/google_tts_gateway.py --force      # tải lại tất cả
    python3 firmware/tools/google_tts_gateway.py --encode-only  # chỉ nén lại từ WAV đã có (vd WAV tự thu âm)

Muốn đổi một câu: sửa PHRASES bên dưới (hoặc thay file WAV trong tools/voice_gw/, PCM 16-bit mono 16 kHz)
rồi chạy lại với --encode-only, sau đó python3 firmware/build.py --demos 07_shower_gateway_s3.
"""
import argparse, os, struct, subprocess, sys, tempfile, urllib.parse, urllib.request, wave

HERE = os.path.dirname(os.path.abspath(__file__))
VOICE = os.path.join(HERE, "voice_gw")
OUT = os.path.join(HERE, "..", "demos", "07_shower_gateway_s3", "gateway_sounds.h")
MAX_STALLS = 30

# Thứ tự phải khớp enum GwSound trong gateway_audio.h
PHRASES = [
    ("pass", "Bạn đã tắm đạt yêu cầu"),
    ("fail", "Bạn tắm chưa đạt, yêu cầu tắm lại"),
    ("card_ok", "Đã nhận thẻ, mời bạn bắt đầu tắm"),
    ("card_need", "Vui lòng quẹt thẻ trước khi tắm"),
    ("no_soap", "Bạn chưa phun xà phòng, vui lòng quay lại trạm phun xà phòng"),
    ("soap_ready", "Trạm xà phòng đã nhận thẻ, mời bạn đứng vào vị trí phun"),
    ("soap_ok", "Đã phun xà phòng xong, mời bạn vào ô tắm"),
    ("soap_short", "Phun xà phòng chưa đủ, vui lòng quẹt thẻ và phun lại"),
    ("soap_low", "Trạm xà phòng sắp hết xà phòng, vui lòng báo người quản lý"),
    ("door_ok", "Mời bạn vào khu sạch"),
    ("door_deny", "Bạn chưa tắm đạt, không được vào khu sạch"),
    ("door_ajar", "Cửa khu sạch đang mở, vui lòng đóng cửa"),
]

STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767]
IDX = [-1, -1, -1, -1, 2, 4, 6, 8]


def adpcm(samples):
    """IMA-ADPCM chuẩn, bắt đầu từ predictor 0 / index 0; 2 mẫu mỗi byte (mẫu đầu ở 4 bit thấp)."""
    pred, idx, out, nib = 0, 0, bytearray(), []
    for s in samples:
        step = STEP[idx]
        diff = s - pred
        code = 0
        if diff < 0:
            code, diff = 8, -diff
        d = step >> 3
        if diff >= step: code |= 4; diff -= step; d += step
        step >>= 1
        if diff >= step: code |= 2; diff -= step; d += step
        step >>= 1
        if diff >= step: code |= 1; d += step
        pred = max(-32768, min(32767, pred - d if code & 8 else pred + d))
        idx = max(0, min(88, idx + IDX[code & 7]))
        nib.append(code)
    if len(nib) & 1:
        nib.append(0)
    for i in range(0, len(nib), 2):
        out.append(nib[i] | (nib[i + 1] << 4))
    return bytes(out)


def tts(text, wav, lang):
    tmp = tempfile.mkdtemp()
    q = urllib.parse.urlencode({"ie": "UTF-8", "client": "gtx", "tl": lang, "q": text})
    req = urllib.request.Request("https://translate.googleapis.com/translate_tts?" + q, headers={"User-Agent": "Mozilla/5.0"})
    mp3 = os.path.join(tmp, "a.mp3")
    with urllib.request.urlopen(req, timeout=20) as r, open(mp3, "wb") as f:
        f.write(r.read())
    # cắt khoảng lặng đầu và cuối, tăng âm lượng nhẹ
    af = ("silenceremove=start_periods=1:start_threshold=-50dB,areverse,"
          "silenceremove=start_periods=1:start_threshold=-50dB,areverse,volume=1.5")
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", mp3, "-af", af,
                    "-ar", "16000", "-ac", "1", "-c:a", "pcm_s16le", wav], check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--encode-only", action="store_true")
    ap.add_argument("--lang", default="vi")
    a = ap.parse_args()
    os.makedirs(VOICE, exist_ok=True)
    items = [(f"stall{i}", f"Ô tắm số {i}") for i in range(1, MAX_STALLS + 1)] + PHRASES
    if not a.encode_only:
        for name, text in items:
            wav = os.path.join(VOICE, name + ".wav")
            if os.path.exists(wav) and not a.force:
                continue
            tts(text, wav, a.lang)
            print(f"{name}: {text}")
    lines = ["// Sinh tự động bởi firmware/tools/google_tts_gateway.py (IMA-ADPCM 4 bit, giọng Google TTS tiếng Việt)",
             "// Mỗi mảng: 'A','D','P','1', tần số mẫu (u32 LE), số mẫu (u32 LE), rồi dữ liệu ADPCM.",
             "#pragma once", "#include <Arduino.h>", ""]
    total = 0
    for name, _ in items:
        with wave.open(os.path.join(VOICE, name + ".wav")) as w:
            if w.getsampwidth() != 2 or w.getnchannels() != 1:
                sys.exit(f"{name}.wav: cần WAV PCM 16-bit mono")
            rate, n = w.getframerate(), w.getnframes()
            pcm = struct.unpack(f"<{n}h", w.readframes(n))
        data = b"ADP1" + struct.pack("<II", rate, n) + adpcm(pcm)
        total += len(data)
        lines.append(f"static const uint8_t GW_SND_{name.upper()}[] PROGMEM = {{")
        for i in range(0, len(data), 32):
            lines.append("  " + ",".join(str(b) for b in data[i:i + 32]) + ",")
        lines.append("};")
    lines.append(f"#define GW_STALL_SOUNDS {MAX_STALLS}")
    lines.append("static const uint8_t *const GW_STALL_SND[] = {" + ", ".join(f"GW_SND_STALL{i}" for i in range(1, MAX_STALLS + 1)) + "};")
    lines.append("static const uint32_t GW_STALL_LEN[] = {" + ", ".join(f"sizeof(GW_SND_STALL{i})" for i in range(1, MAX_STALLS + 1)) + "};")
    lines.append("static const uint8_t *const GW_PHRASE_SND[] = {" + ", ".join(f"GW_SND_{n.upper()}" for n, _ in PHRASES) + "};")
    lines.append("static const uint32_t GW_PHRASE_LEN[] = {" + ", ".join(f"sizeof(GW_SND_{n.upper()})" for n, _ in PHRASES) + "};")
    lines.append("")
    open(OUT, "w").write("\n".join(lines))
    print(f"Đã ghi {os.path.normpath(OUT)} ({total // 1024} KB âm thanh)")


if __name__ == "__main__":
    main()
