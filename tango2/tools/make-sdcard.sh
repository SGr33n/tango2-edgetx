#!/usr/bin/env bash
# Builds the SD card content for the TBS Tango 2 (EdgeTX, display 128x96):
#   official EdgeTX SD pack (bw128x64) + official voice packs + our bw128x96 overlay (+ TBS Agent Lite).
# Usage: tango2/tools/make-sdcard.sh <output-dir> [--tag latest|v2.12.3] [--langs "en it"] [--agent <dir with TBSAGENT/ and TBSAgent.lua>] [--no-overlay]
#   --no-overlay: only the official content (no bw128x96 scripts, no TBS Agent): a clean copy of what EdgeTX publishes.
# Needs: curl, unzip, python3. Everything is downloaded from the official GitHub releases of
# EdgeTX/edgetx-sdcard (structure, scripts) and EdgeTX/edgetx-sdcard-sounds (voices) into a temporary folder.
set -euo pipefail

OUT="${1:?output directory required}"; shift || true
TAG="latest"; LANGS="en it"; AGENT=""; OVERLAY=1
while [ $# -gt 0 ]; do
  case "$1" in
    --tag) TAG="$2"; shift 2;;
    --langs) LANGS="$2"; shift 2;;
    --agent) AGENT="$2"; shift 2;;
    --no-overlay) OVERLAY=0; shift;;
    *) echo "unknown option $1" >&2; exit 2;;
  esac
done

HERE="$(cd "$(dirname "$0")" && pwd)"
TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT
mkdir -p "$OUT"
[ -z "$(ls -A "$OUT")" ] || { echo "$OUT is not empty" >&2; exit 1; }

asset_url() {   # repo tag asset-name
  python3 -I - "$1" "$2" "$3" <<'PY'
import json,sys,urllib.request
repo,tag,name=sys.argv[1:4]
rels=json.load(urllib.request.urlopen(f"https://api.github.com/repos/{repo}/releases?per_page=30"))
if tag=="latest-stable":
    rels=[r for r in rels if not r["prerelease"]]; r=rels[0]
else:
    r=[x for x in rels if x["tag_name"]==tag][0]
name=name.replace("{ver}", r["tag_name"].lstrip("v"))
a=[x for x in r["assets"] if x["name"]==name][0]
print(a["browser_download_url"])
PY
}

echo "==> official SD pack ($TAG, bw128x64)"
curl -sL "$(asset_url EdgeTX/edgetx-sdcard "$TAG" bw128x64.zip)" -o "$TMP/sd.zip"
unzip -q "$TMP/sd.zip" -d "$OUT"

for L in $LANGS; do
  echo "==> official voice pack: $L"
  curl -sL "$(asset_url EdgeTX/edgetx-sdcard-sounds latest-stable "edgetx-sdcard-sounds-$L-{ver}.zip")" -o "$TMP/$L.zip"
  unzip -q "$TMP/$L.zip" -d "$OUT"
done

if [ "$OVERLAY" = 1 ]; then
  echo "==> overlay bw128x96 (scripts adapted to 96 rows)"
  cp -r "$HERE/sd-overlay/bw128x96/." "$OUT/"
  rm -f "$OUT/README.md"   # documentation of the overlay, not part of the card
fi

if [ -n "$AGENT" ]; then
  echo "==> TBS Agent Lite"
  mkdir -p "$OUT/SCRIPTS/TOOLS"
  cp -r "$AGENT/TBSAGENT" "$OUT/SCRIPTS/TOOLS/"
  cp "$AGENT/TBSAgent.lua" "$OUT/SCRIPTS/TOOLS/"
fi

echo "==> checking that every .wav is PCM"
python3 -I - "$OUT" <<'PY'
import os,sys,struct
bad=n=0
for r,_,fs in os.walk(sys.argv[1]):
    for f in fs:
        if f.lower().endswith(".wav"):
            n+=1
            d=open(os.path.join(r,f),"rb").read(36)
            if not (d[:4]==b"RIFF" and d[8:16]==b"WAVEfmt " and struct.unpack("<H",d[20:22])[0]==1):
                bad+=1; print("NOT PCM WAV:",os.path.join(r,f))
print(f"{n} wav files, {bad} not PCM")
sys.exit(1 if bad else 0)
PY
echo "done: $OUT"
