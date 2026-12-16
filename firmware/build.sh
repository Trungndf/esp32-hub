#!/usr/bin/env bash
# Biên dịch các demo trong demos/ thành ảnh flash đầy đủ (merged .bin) và sinh frontend/firmware/catalog.json
# Yêu cầu: arduino-cli + core esp32:esp32 + thư viện WebSockets, ArduinoJson (v7), thư viện libraries/HubClient,
#          python3 + esptool (pip install esptool).
# Tùy chọn môi trường: FQBN, ESPTOOL, BOOT_APP0, ACLI_EXTRA
set -euo pipefail
cd "$(dirname "$0")"

FQBN="${FQBN:-esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,FlashMode=qio}"
ESPTOOL="${ESPTOOL:-python3 -m esptool}"
OUT="../frontend/firmware"
TMP="$(mktemp -d)"
mkdir -p "$OUT"

# boot_app0.bin nằm trong core ESP32 của Arduino
if [ -z "${BOOT_APP0:-}" ]; then
  for base in "${ARDUINO_DIRECTORIES_DATA:-}" "$HOME/.arduino15" "$HOME/Library/Arduino15"; do
    [ -n "$base" ] && [ -d "$base" ] || continue
    BOOT_APP0="$(find "$base/packages/esp32" -name boot_app0.bin 2>/dev/null | sort | tail -1)"
    [ -n "$BOOT_APP0" ] && break
  done
fi
[ -f "${BOOT_APP0:-}" ] || { echo "Không tìm thấy boot_app0.bin (đặt biến BOOT_APP0)"; exit 1; }

# Cho arduino-cli thấy thư viện HubClient trong repo này
export ARDUINO_LIBRARY_ENABLE_UNSAFE_INSTALL=true

for dir in demos/*/; do
  name="$(basename "$dir")"
  echo "==> Biên dịch $name"
  # shellcheck disable=SC2086
  arduino-cli compile --fqbn "$FQBN" --libraries ./libraries ${ACLI_EXTRA:-} --output-dir "$TMP/$name" "$dir"
  $ESPTOOL --chip esp32s3 merge_bin -o "$OUT/$name.merged.bin" --flash_mode keep --flash_freq keep --flash_size keep \
    0x0     "$TMP/$name/$name.ino.bootloader.bin" \
    0x8000  "$TMP/$name/$name.ino.partitions.bin" \
    0xe000  "$BOOT_APP0" \
    0x10000 "$TMP/$name/$name.ino.bin"
done

python3 - <<'PY'
import json, glob, os, hashlib
out = "../frontend/firmware"
items = []
for meta in sorted(glob.glob("demos/*/demo.json")):
    d = json.load(open(meta, encoding="utf-8"))
    name = os.path.basename(os.path.dirname(meta))
    f = f"{name}.merged.bin"
    data = open(os.path.join(out, f), "rb").read()
    d.update(file=f, offset=0, size=len(data), sha256=hashlib.sha256(data).hexdigest(), source=f"firmware/demos/{name}/")
    items.append(d)
cat = {"chip": "ESP32-S3", "config": {"offset": 0x610000, "size": 0x1000}, "firmwares": items}
json.dump(cat, open(os.path.join(out, "catalog.json"), "w", encoding="utf-8"), ensure_ascii=False, indent=2)
print(f"Đã tạo catalog.json với {len(items)} firmware")
PY
rm -rf "$TMP"
