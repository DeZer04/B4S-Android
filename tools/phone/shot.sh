#!/usr/bin/env bash
# Saves the frame a running b4s_gpu presents next (BB_FINAL_DUMP_TRIGGER) as
# build/shots/<name>.png at quarter size (full size with FULL=1): shot.sh [name]
export MSYS_NO_PATHCONV=1
ADB=${ADB:-F:/android-sdk/platform-tools/adb.exe}
SERIAL=${SERIAL:-6018c441}
G=/data/local/tmp/b4s/gate
B=F:/basara_work/B4S-Android
NAME=${1:-shot-$(date +%H%M%S)}
A="$ADB -s $SERIAL"
before=$($A shell "ls $G/dumps/ 2>/dev/null | wc -l")
$A shell touch $G/dump.trigger
for _ in $(seq 40); do
  sleep 0.5
  now=$($A shell "ls $G/dumps/ 2>/dev/null | wc -l")
  [ "$now" -gt "$before" ] && break
done
sleep 0.5
latest=$($A shell "ls -t $G/dumps/ | head -1" | tr -d '\r')
[ -z "$latest" ] && { echo "no dump"; exit 1; }
mkdir -p "$B/build/shots"
$A pull "$G/dumps/$latest" "$B/build/shots/$NAME.raw" > /dev/null
python -I - "$B/build/shots/$NAME.raw" "$B/build/shots/$NAME.png" "${FULL:-0}" <<'PY'
import re, struct, sys, zlib
src, out, full = sys.argv[1], sys.argv[2], sys.argv[3] == '1'
data = open(src, 'rb').read()
m = re.search(r'_(\d+)x(\d+)_(bgra|rgba)', open(src, 'rb').name) or None
w, h = 1920, 1080
# The name of the pulled file was replaced; the size follows from the byte count.
for cw, ch in ((1920, 1080), (1280, 720), (960, 540), (2712, 1220), (1600, 720)):
    if len(data) == cw * ch * 4:
        w, h = cw, ch
s = 1 if full else 4
rows = bytearray()
for y in range(0, h - s + 1, s):
    rows += b'\x00'
    base = y * w * 4
    for x in range(0, w - s + 1, s):
        i = base + x * 4
        rows += bytes((data[i + 2], data[i + 1], data[i]))
ow, oh = len(range(0, w - s + 1, s)), len(range(0, h - s + 1, s))
def chunk(k, d):
    c = k + d
    return struct.pack('>I', len(d)) + c + struct.pack('>I', zlib.crc32(c) & 0xffffffff)
open(out, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', ow, oh, 8, 2, 0, 0, 0)) +
                      chunk(b'IDAT', zlib.compress(bytes(rows))) + chunk(b'IEND', b''))
print(out)
PY
rm -f "$B/build/shots/$NAME.raw"
