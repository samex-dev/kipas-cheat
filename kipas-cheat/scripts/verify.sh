#!/usr/bin/env bash
# Pre-flight checks that run WITHOUT an iOS SDK. Everything a runner can catch late,
# caught here first. Exit code is the verdict.
set -uo pipefail
cd "$(dirname "$0")/.."
fail=0
ok()   { printf '  \033[32mok\033[0m   %s\n' "$1"; }
bad()  { printf '  \033[31mFAIL\033[0m %s\n' "$1"; fail=1; }

echo "[1] C++ compiles, host branch"
g++ -std=c++17 -fsyntax-only -Isrc -Wall -Wextra -Werror -Wno-unused-parameter src/cheat.cpp src/il2cpp_api.cpp src/probe.cpp src/hook.cpp src/traits.cpp \
  && ok "host branch" || bad "host branch"

echo "[2] C++ compiles, Apple branch (iOS-accurate mach stubs)"
g++ -std=c++17 -fsyntax-only -D__APPLE__ -Itest/iosstub -Isrc -Wall -Wextra -Werror -Wno-unused-parameter \
  src/cheat.cpp src/il2cpp_api.cpp src/probe.cpp src/hook.cpp src/traits.cpp && ok "apple branch" || bad "apple branch"
# traits.cpp must be in BOTH lists above: everything real in it is inside
# #if defined(__APPLE__), so a host-only check verifies nothing but the stub.
grep -q 'src/traits.cpp' <(sed -n '1,25p' scripts/verify.sh) || bad "traits.cpp not checked on either branch"

tmp_v="$(mktemp -d)"
trap 'rm -rf "$tmp_v"' EXIT
echo "[12b] the trait scanner uses the submap-aware walker"
# vm_region_64() reports the top-level arena mapping on iOS, not the committed heap inside it.
# That single call is why v22 logged "found 0 array(s)" while the probe dumped the same block.
# Write to a file and grep the FILE: `code_only ... | grep -q` makes grep exit on the first
# match, sed then dies of SIGPIPE, and `set -o pipefail` turns that success into a failure.
code_only() { sed -e 's://.*::' -e '/^\s*\*/,/^\s*\*\//d' "$1" > "$tmp_v/traits.code"; }
code_only src/traits.cpp
if grep -q 'vm_region_recurse_64' "$tmp_v/traits.code" &&
   ! grep -qE '(^|[^e_])vm_region_64\(' "$tmp_v/traits.code"; then
  ok "vm_region_recurse_64 only"
else bad "traits.cpp still uses vm_region_64 (misses the heap)"; fi
if grep -qE 'region_writable\(' "$tmp_v/traits.code"; then
  bad "submap-blind writability gate is back (refuses real heap writes)"
else ok "writes authorised by vm_write alone"; fi

echo "[13] trait scanner actually works, executed against a fake address space"
t13="$(mktemp -d)"
if g++ -std=c++17 -O1 -pthread -D__APPLE__ -Itest/iosstub -Isrc -Wall -Wextra -Werror -Wno-unused-parameter \
     -o "$t13/ts" test/traits_scan.cpp src/traits.cpp 2>"$t13/cc"; then
  if out="$("$t13/ts" 2>&1)"; then
    echo "$out" | grep -v '^  ok' | sed 's/^/       /'
    ok "traits scan test"
  else
    echo "$out" | sed 's/^/       /'
    bad "traits scan test failed"
  fi
else
  sed 's/^/       /' "$t13/cc" | head -20
  bad "traits scan test did not build"
fi
rm -rf "$t13"

echo "[3] no macOS-only mach calls leaked back in"
if grep -nE '(^|[^a-z_])mach_vm_(read_overwrite|region_recurse)' src/*.cpp | grep -v '//' | grep -q .; then
  bad "mach_vm_* call present (iOS has only vm_*)"
else ok "vm_* only"; fi

echo "[4] workflow YAML parses and keeps the pieces we need"
python3 - <<'PY' && ok "phone.yml" || exit 1
import yaml, sys
d = yaml.safe_load(open('.github/workflows/phone.yml'))
steps = [s.get('name') or s.get('uses') for s in d['jobs']['go']['steps']]
for need in ('Build the dylib', 'Unpack the project zip', 'Set up Theos (macOS)'):
    assert need in steps, need
assert 'targets' in d[True]['workflow_dispatch']['inputs'], 'targets input missing'
assert 'fromJSON(needs.plan.outputs.matrix)' in str(d['jobs']['go']['strategy'])
PY

echo "[5] config JSON template is valid JSON"
python3 - <<'PY' && ok "template" || exit 1
import re, json
s = open('src/config_json.mm').read()
json.loads(re.search(r'R"JSON\((.*?)\)JSON"', s, re.S).group(1))
PY

echo "[5b] Makefile disables codesigning (no ldid on runners)"
grep -qE '^TARGET_CODESIGN *:=' Makefile && ok "TARGET_CODESIGN empty" || bad "codesign not disabled"
grep -q -- '-Wno-error' Makefile && ok "warnings cannot fail the build" || bad "-Werror still kills builds"

echo "[6] shell scripts parse"
for f in scripts/*.sh build_mac.sh; do bash -n "$f" && ok "$f" || bad "$f"; done

echo "[7] the ldid shim the workflow writes actually works"
tmp=$(mktemp -d); printf '#!/bin/sh\n' > "$tmp/target"
printf '#!/bin/sh\nfor a in "$@"; do case "$a" in -*) ;; *) f="$a";; esac; done\necho SIGNED: $f\n' > "$tmp/ldid"
chmod +x "$tmp/ldid"
out=$("$tmp/ldid" -S -M "$tmp/target")
[ "$out" = "SIGNED: $tmp/target" ] && ok "shim picks last non-flag arg" || bad "shim broke: $out"

echo "[8] injector round-trip on a synthetic IPA"
python3 test/make_fake_ipa.py >/dev/null 2>&1 || bad "could not build fake ipa"
printf 'FAKE\n' > "$tmp/fake.dylib"
if python3 tools/inject.py --ipa test/fake.ipa --dylib "$tmp/fake.dylib" --out "$tmp/out.ipa" >/dev/null 2>&1; then
  python3 - "$tmp/out.ipa" <<'PY' && ok "LC_LOAD_DYLIB + plist patch" || bad "injector output wrong"
import sys, zipfile, plistlib, lief
z = zipfile.ZipFile(sys.argv[1])
app = [n for n in z.namelist() if n.endswith('.app/Info.plist')][0].rsplit('/Info.plist',1)[0]
info = plistlib.loads(z.read(app + '/Info.plist'))
assert info.get('UIFileSharingEnabled') is True
exe = app + '/' + info['CFBundleExecutable']
open('/tmp/_exe','wb').write(z.read(exe))
b = lief.parse('/tmp/_exe')
libs = [c.name for c in (list(b)[0] if isinstance(b, lief.MachO.FatBinary) else b).libraries]
assert '@executable_path/Frameworks/KipasCheat.dylib' in libs, libs
PY
else bad "injector failed"; fi
rm -rf "$tmp" test/_stage test/fake.ipa 2>/dev/null

echo "[9] menu cannot be skipped by a missing windowScene"
grep -q 'ensureVisible' src/menu.mm && ok "retry path present" || bad "menu still one-shot"
grep -q 'if (self.overlay) return;' src/menu.mm && bad "old early-return is back" || ok "no early-return"
grep -q 'UISceneDidActivateNotification' Tweak.xm && ok "scene observer" || bad "no scene observer"
grep -q 'src/klog.mm' Makefile && ok "klog compiled in" || bad "klog.mm missing from Makefile"
grep -q 'kipas_log' Tweak.xm && ok "ctor logs to Documents" || bad "no ctor log (debugging blind)"
grep -q 'kipas_cheat.log' src/klog.mm && ok "log filename" || bad "log filename wrong"

echo "[10] ObjC++/Logos sources only touch members that exist (stand-in for the compiler)"
if python3 scripts/check_symbols.py; then ok "member check"; else bad "member check"; fi

# ...and the checker itself must fail on a deliberately broken member, or it proves nothing.
t2=$(mktemp -d)
cp Tweak.xm "$t2/Tweak.xm.good"
sed -i.bak 's/kipas::engine()\.master()/cfg.master/' Tweak.xm && rm -f Tweak.xm.bak
if python3 scripts/check_symbols.py >/dev/null 2>&1; then
  bad "checker missed an injected bad member - it is useless"
else
  ok "checker catches a bad member"
fi
cp "$t2/Tweak.xm.good" Tweak.xm
rm -rf "$t2"

echo "[11] the overlay cannot eat the game's touches"
grep -q 'KipasPassthroughView' src/menu.mm && ok "pass-through root view" || bad "overlay swallows touches"
grep -q 'hitTest' src/menu.mm && ok "hitTest override" || bad "no hitTest override"
grep -q 'KipasPassthroughWindow' src/menu.mm && ok "pass-through window" || bad "window swallows touches"

echo "[11c] workflow defaults mean one tap, not five"
if python3 scripts/check_workflow.py; then ok "workflow defaults"; else bad "workflow defaults"; fi

echo "[12] the probe cannot wedge the device"
grep -q 'g_running.compare_exchange_strong' src/probe.cpp && ok "single-flight" || bad "concurrent probes possible"
grep -q 'kGlobalBudgetMs' src/probe.cpp && ok "global time budget" || bad "no time budget"
grep -q 'budget hit' src/probe.cpp && ok "budget breadcrumb" || bad "no progress logging"

echo "[11b] the tuning-key matcher only accepts exact, NUL-terminated keys"
t3=$(mktemp -d)
if g++ -std=c++17 -O2 -o "$t3/pm" test/probe_matcher.cpp && "$t3/pm" >/dev/null; then
  ok "matcher"
else
  bad "matcher"
fi
rm -rf "$t3"

echo
[ "$fail" -eq 0 ] && echo "ALL CHECKS PASSED" || echo "SOMETHING FAILED"
exit "$fail"
