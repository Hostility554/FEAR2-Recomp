#!/bin/sh
# Re-lift, rebuild and run the game headless with a time limit. Usage: tools/scripts/relift.sh [seconds] [extra env]
set -e
cd "$(dirname "$0")/../.."
GAME="$PWD/F.E.A.R. 2: Project Origin (v.1.1) [Steam-Rip]/FEAR 2"
cmake --build build/macos-arm64 --target recomp >/dev/null
./build/macos-arm64/tools/recomp/recomp lift "$GAME/FEAR2.exe" --out generated --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt --include-dead | grep -E 'lifted|unimpl'
cmake --build build/macos-arm64 2>&1 | grep -E 'error|undefined' || true
mkdir -p build/run && cd build/run
FEAR2_DATA_DIR=$PWD/data perl -e 'alarm shift; exec @ARGV' "${1:-60}" ../macos-arm64/fear2 --game "$GAME" > log.txt 2>&1 || echo "exit $?"
