#!/bin/sh
# Puts a development build into the local flasher mirror: firmware-dev/ with latest.json and builds.json in the
# site's format. Usage: publish-dev.sh BUILD_DIR [BUILD_STAMP]
#   BUILD_DIR: the PlatformIO build folder (firmware-*.bin and firmware-*.factory.bin)
#   BUILD_STAMP: yyyy-mm-dd-hhmm, by default the time of the image
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out="$here/firmware-dev"
dir=$1
update=$(ls "$dir"/firmware-*.bin | grep -v factory | head -1)
full=$(ls "$dir"/firmware-*.factory.bin | head -1)
stamp=${2:-$(date -r "$update" +%Y-%m-%d-%H%M)}
mkdir -p "$out"
cp "$update" "$out/" && cp "$full" "$out/"
python3 -I - "$out" "$(basename "$update")" "$(basename "$full")" "$stamp" <<'EOF'
import hashlib, json, re, sys
from pathlib import Path
out, update, full, stamp = Path(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
def info(name, offset):
    b = (out / name).read_bytes()
    return {"file": name, "bytes": len(b), "sha256": hashlib.sha256(b).hexdigest(), "md5": hashlib.md5(b).hexdigest(), "offset": offset}
version = re.search(r"-(\d+\.\d+\.\d+\.[0-9a-f]+)\.bin$", update).group(1)
latest = {"board": "Elecrow ThinkNode M9", "chip": "ESP32-S3", "version": version, "build": stamp,
          "update": info(update, "0x10000"), "full": info(full, "0x0")}
(out / "latest.json").write_text(json.dumps(latest, indent=1) + "\n")
# the app's ELF digest, as the page reads it from the M9 (esp_app_desc_t, 144 bytes into the app image)
elf = (out / update).read_bytes()[32 + 144: 32 + 176].hex()
path = out / "builds.json"
builds = json.loads(path.read_text())["builds"] if path.exists() else []
builds = [b for b in builds if b["elf"] != elf]
builds.insert(0, {"build": stamp, "version": version, "elf": elf})
path.write_text(json.dumps({"builds": builds[:30]}, indent=1) + "\n")
keep = {update, full}
for f in out.glob("firmware-*.bin"):
    if f.name not in keep and f.stat().st_mtime < (out / update).stat().st_mtime - 86400 * 14:
        f.unlink()
print(stamp, version, elf[:12])
EOF
