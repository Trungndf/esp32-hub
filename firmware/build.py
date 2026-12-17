#!/usr/bin/env python3
"""
Biên dịch các demo trong demos/ cho nhiều dòng chip, gộp thành ảnh flash đầy đủ (merged .bin)
và sinh frontend/firmware/catalog.json cho trang "Nạp firmware".

Yêu cầu: arduino-cli + core esp32:esp32 (2.0.x hoặc 3.x) + thư viện WebSockets (Links2004),
         ArduinoJson v7, thư viện libraries/HubClient (có sẵn trong repo), pip install esptool.

Cách dùng:
    python3 build.py                      # dựng tất cả demo cho tất cả chip
    python3 build.py --targets esp32c3    # chỉ dựng cho một số chip
    python3 build.py --demos 06_shower_node_c3 # chỉ dựng một số demo

Biến môi trường tùy chọn: ARDUINO_CLI, ESPTOOL, BOOT_APP0, ACLI_EXTRA (tham số thêm cho arduino-cli compile).
"""
import argparse, glob, hashlib, json, os, shlex, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "frontend", "firmware")

# Mỗi target = một tổ hợp (dòng chip, dung lượng flash, PSRAM) cho ra một bản dựng riêng.
#  image_offset luôn là 0x0: ảnh gộp (merged) đã đệm sẵn khoảng trống phía trước bootloader.
#  boot_offset là địa chỉ bootloader khi gộp: 0x1000 cho ESP32/S2, 0x0 cho S3/C3.
TARGETS = [
    dict(id="esp32s3-n16r8", chip="ESP32-S3", esptool_chip="esp32s3", boot_offset=0x0, layout="16mb",
         name="ESP32-S3 N16R8 (flash 16MB, PSRAM OPI)", flash_mb=16, psram=True,
         fqbn="esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,FlashMode=qio"),
    dict(id="esp32s3", chip="ESP32-S3", esptool_chip="esp32s3", boot_offset=0x0, layout="4mb",
         name="ESP32-S3 khác (flash từ 4MB, không PSRAM)", flash_mb=4,
         fqbn="esp32:esp32:esp32s3:FlashSize=4M,PSRAM=disabled,CDCOnBoot=cdc,FlashMode=dio"),
    dict(id="esp32", chip="ESP32", esptool_chip="esp32", boot_offset=0x1000, layout="4mb",
         name="ESP32 DevKit / WROOM / WROVER (flash từ 4MB)", flash_mb=4,
         fqbn="esp32:esp32:esp32:FlashMode=dio"),
    dict(id="esp32s2", chip="ESP32-S2", esptool_chip="esp32s2", boot_offset=0x1000, layout="4mb",
         name="ESP32-S2 (flash từ 4MB)", flash_mb=4,
         fqbn="esp32:esp32:esp32s2:CDCOnBoot=cdc,FlashMode=dio"),
    dict(id="esp32c3", chip="ESP32-C3", esptool_chip="esp32c3", boot_offset=0x0, layout="4mb",
         name="ESP32-C3 (flash từ 4MB)", flash_mb=4,
         fqbn="esp32:esp32:esp32c3:CDCOnBoot=cdc,FlashMode=dio"),
]
LAYOUT_CONFIG = {"16mb": 0x610000, "4mb": 0x310000}   # địa chỉ phân vùng hubcfg, khớp layouts/*.csv
LAYOUT_APP_SIZE = {"16mb": 0x300000, "4mb": 0x180000}  # kích thước app0, khớp layouts/*.csv
CONFIG_SIZE = 0x1000


def find_boot_app0():
    if os.environ.get("BOOT_APP0"):
        return os.environ["BOOT_APP0"]
    bases = [os.environ.get("ARDUINO_DIRECTORIES_DATA", ""), os.path.expanduser("~/.arduino15"),
             os.path.expanduser("~/Library/Arduino15"), os.path.expandvars("%LOCALAPPDATA%/Arduino15")]
    for b in bases:
        if not b or not os.path.isdir(os.path.join(b, "packages", "esp32")):
            continue
        hits = sorted(glob.glob(os.path.join(b, "packages", "esp32", "**", "boot_app0.bin"), recursive=True))
        if hits:
            return hits[-1]
    sys.exit("Không tìm thấy boot_app0.bin (đặt biến môi trường BOOT_APP0)")


def run(cmd, **kw):
    print("  $", " ".join(shlex.quote(c) for c in cmd))
    subprocess.run(cmd, check=True, **kw)


def write_catalog():
    # catalog.json được dựng lại từ các file .bin hiện có trong frontend/firmware (nên dựng một phần vẫn đúng)
    cat_path = os.path.join(OUT, "catalog.json")
    cat_targets = [{
        "id": t["id"], "chip": t["chip"], "name": t["name"], "flash_mb": t["flash_mb"], "psram": t.get("psram", False),
        "image_offset": 0, "boot_offset": t["boot_offset"], "app_offset": 0x10000,
        "config_offset": LAYOUT_CONFIG[t["layout"]], "config_size": CONFIG_SIZE,
    } for t in TARGETS]
    fws = []
    for meta in sorted(glob.glob(os.path.join(HERE, "demos", "*", "demo.json"))):
        d = json.load(open(meta, encoding="utf-8"))
        name = os.path.basename(os.path.dirname(meta))
        b = {}
        for t in TARGETS:
            f = f"{name}.{t['id']}.bin"
            p = os.path.join(OUT, f)
            if os.path.exists(p):
                data = open(p, "rb").read()
                b[t["id"]] = {"file": f, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        d.update(builds=b, source=f"firmware/demos/{name}/")
        fws.append(d)
    json.dump({"schema": 2, "targets": cat_targets, "firmwares": fws},
              open(cat_path, "w", encoding="utf-8"), ensure_ascii=False, indent=2)
    print(f"Đã tạo catalog.json: {len(fws)} firmware x {len(TARGETS)} loại board")



def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--targets", nargs="*", help="id target cần dựng (mặc định: tất cả)")
    ap.add_argument("--demos", nargs="*", help="tên thư mục demo cần dựng (mặc định: tất cả)")
    ap.add_argument("--catalog-only", action="store_true", help="chỉ sinh lại catalog.json từ các file .bin đã có, không biên dịch")
    a = ap.parse_args()

    if a.catalog_only:
        write_catalog()
        return
    cli = os.environ.get("ARDUINO_CLI", "arduino-cli")
    esptool = shlex.split(os.environ.get("ESPTOOL", f"{sys.executable} -m esptool"))
    extra = shlex.split(os.environ.get("ACLI_EXTRA", ""))
    boot_app0 = find_boot_app0()

    targets = [t for t in TARGETS if not a.targets or t["id"] in a.targets]
    demo_dirs = sorted(d for d in glob.glob(os.path.join(HERE, "demos", "*")) if os.path.isdir(d))
    demo_dirs = [d for d in demo_dirs if not a.demos or os.path.basename(d) in a.demos]
    if not targets or not demo_dirs:
        sys.exit("Không có gì để dựng (kiểm tra --targets / --demos)")

    os.makedirs(OUT, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="hubfw_")
    builds = {}   # (demo, target_id) -> file
    try:
        for d in demo_dirs:
            name = os.path.basename(d)
            meta = json.load(open(os.path.join(d, "demo.json"), encoding="utf-8"))
            allowed = meta.get("targets")   # demo.json có thể giới hạn loại board (vd chỉ ESP32-S3)
            for t in targets:
                if allowed and t["id"] not in allowed:
                    print(f"--- bỏ qua {name} / {t['id']} (demo.json chỉ hỗ trợ {', '.join(allowed)})")
                    continue
                print(f"==> {name} / {t['id']}")
                sk = os.path.join(tmp, t["id"], name)          # tên thư mục sketch phải trùng tên .ino
                shutil.copytree(d, sk)
                shutil.copy(os.path.join(HERE, "layouts", t["layout"] + ".csv"), os.path.join(sk, "partitions.csv"))
                outdir = os.path.join(tmp, "out", t["id"], name)
                run([cli, "compile", "--fqbn", t["fqbn"], "--libraries", os.path.join(HERE, "libraries"),
                     "--build-property", f"upload.maximum_size={LAYOUT_APP_SIZE[t['layout']]}",
                     *extra, "--output-dir", outdir, sk])
                merged = os.path.join(OUT, f"{name}.{t['id']}.bin")
                run([*esptool, "--chip", t["esptool_chip"], "merge_bin", "-o", merged,
                     "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep",
                     hex(t["boot_offset"]), os.path.join(outdir, f"{name}.ino.bootloader.bin"),
                     "0x8000", os.path.join(outdir, f"{name}.ino.partitions.bin"),
                     "0xe000", boot_app0,
                     "0x10000", os.path.join(outdir, f"{name}.ino.bin")])
                builds[(name, t["id"])] = os.path.basename(merged)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    write_catalog()

if __name__ == "__main__":
    main()
