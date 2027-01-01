#!/usr/bin/env bash
# One-command build + inject on a Mac, no GitHub required.
#
#   ./build_mac.sh                       # uses input/KIPAS_FC.ipa
#   ./build_mac.sh ~/Downloads/KIPAS_FC.ipa
#
# Needs: Xcode command line tools, git, curl, python3. Installs Theos itself.
set -euo pipefail
cd "$(dirname "$0")"

IPA="${1:-input/KIPAS_FC.ipa}"
if [ ! -f "$IPA" ]; then
  echo "usage: ./build_mac.sh path/to/KIPAS_FC.ipa" >&2
  echo "       (no IPA at $IPA)" >&2
  exit 1
fi

./scripts/setup-theos.sh
export THEOS="${THEOS:-$HOME/theos}"

echo "== compiling"
make clean >/dev/null 2>&1 || true
make FINALPACKAGE=1

DYLIB="$(find .theos/obj -name 'KipasCheat.dylib' | head -n1)"
if [ -z "$DYLIB" ]; then
  echo "!! the build produced no dylib — scroll up for the first compiler error" >&2
  exit 1
fi
echo "== dylib: $DYLIB"
mkdir -p build && cp "$DYLIB" build/KipasCheat.dylib

echo "== installing lief"
python3 -m pip install --quiet "lief>=0.14" \
  || python3 -m pip install --quiet --break-system-packages "lief>=0.14" \
  || { echo "!! pip refused; try: python3 -m venv .venv && .venv/bin/pip install lief" >&2; exit 1; }

echo "== injecting"
python3 tools/inject.py --ipa "$IPA" --dylib build/KipasCheat.dylib --out kipas_patched.ipa

echo
echo "done -> kipas_patched.ipa"
echo "sign it with Sideloadly (free Apple ID = 7 days), then trust the profile in Settings."
