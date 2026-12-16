#!/usr/bin/env python3
"""
Tạo câu thông báo giọng Google (tiếng Việt) cho demo tắm, rồi nhúng vào firmware.
Dùng dịch vụ đọc của Google Dịch (không chính thức, không cần API key; mỗi câu tối đa ~200 ký tự).
Cần ffmpeg trong PATH.

    python3 firmware/tools/google_tts.py
    python3 firmware/tools/google_tts.py --fail "Bạn tắm chưa đạt, yêu cầu tắm lại"

Sau đó chạy: python3 firmware/build.py --demos 04_shower_control 05_shower_button
"""
import argparse, os, subprocess, sys, tempfile, urllib.parse, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
VOICE = os.path.join(HERE, "voice")

ap = argparse.ArgumentParser()
ap.add_argument("--start", default="Bắt đầu tính lượng nước tắm")
ap.add_argument("--pass", dest="pass_", default="Bạn đã tắm đạt yêu cầu")
ap.add_argument("--fail", default="Bạn tắm chưa đạt, yêu cầu tắm lại")
ap.add_argument("--lang", default="vi")
ap.add_argument("--card-ok", default="Đã nhận thẻ, mời bạn bắt đầu tắm")
ap.add_argument("--card-need", default="Vui lòng quẹt thẻ trước khi tắm")
ap.add_argument("--stalls", type=int, default=6, help="số ô tắm cần câu \"Ô tắm số N\" (demo 05)")
a = ap.parse_args()

os.makedirs(VOICE, exist_ok=True)
tmp = tempfile.mkdtemp()
NUM = ["một", "hai", "ba", "bốn", "năm", "sáu", "bảy"]
items = [("start", a.start), ("pass", a.pass_), ("fail", a.fail)]
items += [("card_ok", a.card_ok), ("card_need", a.card_need)]
items += [(f"stall{i + 1}", f"Ô tắm số {NUM[i]}") for i in range(min(a.stalls, 7))]
for name, text in items:
    q = urllib.parse.urlencode({"ie": "UTF-8", "client": "gtx", "tl": a.lang, "q": text})
    req = urllib.request.Request("https://translate.googleapis.com/translate_tts?" + q,
                                 headers={"User-Agent": "Mozilla/5.0"})
    mp3 = os.path.join(tmp, name + ".mp3")
    with urllib.request.urlopen(req, timeout=20) as r, open(mp3, "wb") as f:
        f.write(r.read())
    wav = os.path.join(VOICE, name + ".wav")
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", mp3, "-af",
                    "silenceremove=start_periods=1:start_threshold=-50dB,volume=1.5",
                    "-ar", "16000", "-ac", "1", "-c:a", "pcm_s16le", wav], check=True)
    print(f"{name}: {text}")

subprocess.run([sys.executable, os.path.join(HERE, "wav2h.py"),
                *(os.path.join(VOICE, n + ".wav") for n in ("start", "pass", "fail")),
                "--stalls", *(os.path.join(VOICE, f"stall{i + 1}.wav") for i in range(min(a.stalls, 7))),
                "--extra", *(f"{n}={os.path.join(VOICE, n + '.wav')}" for n in ("card_ok", "card_need"))], check=True)
