#!/usr/bin/env python3
"""Puts the dictionary of Meshtastic's TAK packets into the firmware.

  gen-takdict.py <device-ui folder>

Reads tak/dict_non_aircraft.zstd of the device-ui folder and writes source/graphics/TFT/KeyboardViewTakDict.c,
which holds its bytes. Run it after replacing the dictionary.
"""
import hashlib
import pathlib
import sys

ui = pathlib.Path(sys.argv[1])
data = (ui / "tak/dict_non_aircraft.zstd").read_bytes()
lines = ["// The zstd dictionary of Meshtastic's TAK packets (tak/README.md). Made by tools/gen-takdict.py; do not edit.",
         f"// SHA-256 {hashlib.sha256(data).hexdigest()}",
         "#if HAS_TFT && defined(USE_KEYBOARD_VIEW)", "",
         f"const unsigned int kbview_tak_dict_size = {len(data)};",
         f"const unsigned char kbview_tak_dict[{len(data)}] = {{"]
for at in range(0, len(data), 32):
    lines.append(",".join(str(b) for b in data[at:at + 32]) + ",")
lines += ["};", "", "#endif", ""]
(ui / "source/graphics/TFT/KeyboardViewTakDict.c").write_text("\n".join(lines))
print(len(data), "bytes")
