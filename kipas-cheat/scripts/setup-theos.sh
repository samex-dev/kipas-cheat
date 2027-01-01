#!/usr/bin/env bash
# Installs Theos + the iOS SDKs on macOS — a GitHub macOS runner or your own Mac.
# Idempotent: re-running only fills in what is missing.
#
#   ./scripts/setup-theos.sh
#   export THEOS="$HOME/theos"    # afterwards, if you do not use the default
#
# Linux hosts need the cross toolchain, which is not what this script does —
# the workflows use Randomblock1/theos-action for the Ubuntu runner instead.
set -euo pipefail

THEOS_DIR="${THEOS:-$HOME/theos}"

case "$(uname -s)" in
  Darwin) ;;
  *)
    echo "setup-theos.sh is the macOS path. On Linux use Randomblock1/theos-action" >&2
    echo "in a workflow, or install the theos cross toolchain yourself, then export THEOS." >&2
    exit 1
    ;;
esac

echo "== host: $(uname -s) $(uname -m) / $(sw_vers -productVersion 2>/dev/null || echo unknown)"

if [ ! -d "$THEOS_DIR/makefiles" ]; then
  echo "== cloning theos into $THEOS_DIR"
  git clone --recursive --depth 1 https://github.com/theos/theos.git "$THEOS_DIR"
else
  echo "== theos already present at $THEOS_DIR"
fi

# Theos ships its own ldid binaries per host arch; they arrive non-executable.
chmod +x "$THEOS_DIR"/bin/* 2>/dev/null || true
if [ ! -x "$THEOS_DIR/bin/ldid" ]; then
  for cand in ldid_macosx_arm64 ldid_macosx_x86_64; do
    if [ -x "$THEOS_DIR/bin/$cand" ]; then ln -sf "$cand" "$THEOS_DIR/bin/ldid"; break; fi
  done
fi

if ! ls "$THEOS_DIR"/sdks/*.sdk >/dev/null 2>&1; then
  echo "== fetching iOS SDKs"
  # Straight git clone: no tarball extraction, no `sort -V` (BSD sort on macOS has no -V).
  git clone --depth 1 https://github.com/theos/sdks.git "$THEOS_DIR/sdks"
fi

newest="$(ls -d "$THEOS_DIR"/sdks/*.sdk 2>/dev/null | python3 -c '
import re, sys
paths = [l.strip() for l in sys.stdin if l.strip()]
def key(p):
    m = re.search(r"(\d+)\.(\d+)", p.rsplit("/", 1)[-1])
    return tuple(int(x) for x in m.groups()) if m else (0, 0)
print(max(paths, key=key) if paths else "")
' || true)"
if [ -z "$newest" ]; then
  echo "!! no .sdk landed in $THEOS_DIR/sdks — the download or the network is the problem" >&2
  exit 1
fi

echo "== THEOS=$THEOS_DIR"
echo "== sdk=$(basename "$newest")"
echo "== clang=$(xcrun --sdk iphoneos --find clang 2>/dev/null || echo '(xcrun missing)')"
echo "== ldid=$(ls "$THEOS_DIR"/bin/ldid* 2>/dev/null | head -n1 || echo '(theos ldid missing)')"
echo "== make=$(command -v make || echo missing)  xcode=$(xcodebuild -version 2>/dev/null | head -n1 || echo none)"

if [ -n "${GITHUB_ENV:-}" ]; then
  echo "THEOS=$THEOS_DIR" >> "$GITHUB_ENV"
fi
