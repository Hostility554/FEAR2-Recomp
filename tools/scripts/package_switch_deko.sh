#!/bin/bash
# Packages the Switch build as an SD card layout: switch/fear2/fear2.nro, zipped.
# Copy the zip's contents to the root of the SD card, then the game's "FEAR 2"
# folder (with FEAR2.exe) into switch/fear2/. Start it by title takeover:
# hold R while launching any installed game, then pick FEAR 2 in the Homebrew Menu.
# Usage: package_switch.sh [build dir (build/switch)] [output dir (build/package/switch)] [shader pack (build/shaders/dx9/fear2.dkshpack)]
set -euo pipefail
cd "$(dirname "$0")/../.."
BUILD=${1:-build/switch-deko}
OUT=${2:-build/package/switch-deko}
NRO=$BUILD/fear2.nro
[ -f "$NRO" ] || { echo "no $NRO: cmake --preset switch && cmake --build build/switch" >&2; exit 1; }
rm -rf "$OUT/sd" && mkdir -p "$OUT/sd/switch/fear2"
cp "$NRO" "$OUT/sd/switch/fear2/fear2.nro"
# The renderer's shader pack (game-derived; tools/scripts/dx9_shader_census.py).
PACK=${3:-build/shaders/dx9/fear2.dkshpack}
if [ -f "$PACK" ]; then cp "$PACK" "$OUT/sd/switch/fear2/"; else echo "warning: no $PACK (run dx9_shader_census.py): nothing will draw" >&2; fi
python3 tools/scripts/build_deko_ffp_shaders.py
cp build/shaders/deko-ffp/*.dksh "$OUT/sd/switch/fear2/"
cp third_party/deko_ffp/LICENSE "$OUT/sd/switch/fear2/DXVK-FFP-LICENSE"
# Overlay installs must also replace an old diagnostic env.txt on the SD card.
cat > "$OUT/sd/switch/fear2/env.txt" <<'EOF'
# Normal play: diagnostics disabled; renderer fixes use their built-in defaults.
EOF
cat > "$OUT/sd/switch/fear2/put the FEAR 2 folder here.txt" <<'EOF'
Copy the game's "FEAR 2" folder (the one with FEAR2.exe, Steam v1.1) into
this folder, so that this file sits next to "FEAR 2". The log is fear2.log here.
Start FEAR 2 by title takeover: hold R while launching any installed game, then
pick FEAR 2 in the Homebrew Menu (from the Album it has too little memory).
EOF
rm -f "$OUT/FEAR2-switch.zip"
(cd "$OUT/sd" && zip -qr ../FEAR2-switch.zip switch)
echo "$OUT/FEAR2-switch.zip ($(du -h "$NRO" | cut -f1) NRO)"
