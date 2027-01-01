# KipasCheat — KIPAS FC trainer for iOS (com.kipas.localbeta)

KIPAS FC is a community fork of FC Mobile: Unity engine, IL2CPP scripting backend, bundle id
`com.kipas.localbeta`, version 28.1.01, build 40264. That makes it a **tweakable target** — the
game ships `UnityFramework.framework` with the standard `il2cpp_*` C API still exported, so a dylib
dropped into the bundle can reach managed objects directly, no jailbreak required.

This repo builds that dylib, injects it into the IPA, and hands you back a single file to sign with
Sideloadly / ESign. Everything happens in GitHub Actions — no Mac, no jailbreak, no local toolchain.

---

## What it does

| Feature | Mechanism | What it defeats / what catches it |
|---|---|---|
| **Ball magnet** (auto-dribble core) | Reads the controlled player's `Transform`, pins the ball `0.55 m` in front of it every `50 ms` | Pure client-side position write. Server never sees a lie it can check unless the ball is server-owned mid-match |
| **Auto dribble / auto skill** | Invokes the game's own dribble method on your player, gated by defender distance and a cooldown | Uses legitimate game functions, so animation/state stay consistent. Cooldown too short = animation desync, which is the usual client-side tell |
| **Field rules** | Generic read/modify/write on any managed field: `set`, `add`, `mul` at 20 Hz | Works on `moveSpeed`, `stamina`, skill levels, cooldowns, whatever the dump gives you. Values that the server recomputes each tick get overwritten back — that's the signal, not a bug |
| **Live menu** | Draggable `K` button, panel with master / magnet / dribble / rules switches and a speed multiplier | In-process UIKit overlay, no separate app, no jailbreak injection surface |

Everything the engine touches is named in a JSON file on disk. A game patch that renames classes
costs you a JSON edit and a relaunch — not a rebuild.

---

## Layout

```
Tweak.xm                 theos entry point: load config, start engine, install menu
src/il2cpp_api.{hpp,cpp} il2cpp_* binding, managed field access, heap instance scan, Transform bridge
src/cheat.{hpp,cpp}      the 20 Hz trainer loop: rules, magnet, dribble
src/config.hpp           every tunable the engine reads
src/config_json.mm       JSON <-> Config, plus the template written on first launch
src/menu.mm              floating button + control panel (UIKit)
tools/inject.py          IPA surgery: dylib placement, LC_LOAD_DYLIB, signature strip, repack
scripts/setup-theos.sh   installs theos + iOS SDKs on macOS (runner or your own Mac)
build_mac.sh             local one-command build + inject on macOS
PUSH.md                  the file list and the exact commands to get this onto GitHub
scripts/grep_dump.py     turns dump.cs into a candidate list + config skeleton
.github/workflows/dump.yml    Il2CppDumper on the runner -> dump.cs + report
.github/workflows/build.yml   Theos build -> inject -> patched IPA artifact
test/make_fake_ipa.py    synthetic IPA used to verify the injector without a 119 MB round trip
```

---

## Route A — everything through GitHub

**1. Get the IPA.** The one from `kipasfcmobile.com` (119 MB) is fine *if its binary is decrypted*
(`cryptid == 0`). The injector refuses encrypted binaries with an explicit message rather than
shipping a broken bundle.

**2. Dump the symbols.** Actions → `dump-il2cpp` → Run workflow → paste a direct URL to the IPA
(or commit it to `input/KIPAS_FC.ipa`). When it finishes, download the `il2cpp-dump` artifact.
`docs/dump_report.txt` inside it is a filtered list — classes whose names smell like `Player`,
`Ball`, `Dribble`, `Stamina`, plus their statics. Static singleton fields are the money find:
`public static PlayerController Instance;` beats a heap scan every time.

**3. Draft the config.** Copy `docs/kipas_cheat.example.json` and swap the placeholders for what
the report shows. That file is not baked into the build — it lives on the phone (step 5), so a name
fix never costs you a recompile.

**4. Build and inject.** Actions → `build-ipa` → Run workflow → `ipa_url` = your direct IPA link.
Artifacts, one set per runner:

- `kipas-ipa-<runner>` — the sideload target
- `kipas-dylib-<runner>` — the raw dylib, for jailbreak or manual injection
- `kipas-deb-<runner>` — Theos package for jailbroken devices (`com.kipas.localbeta` filter baked in),
  produced only when the runner has `dpkg-deb` (macOS images usually do not)

**5. Install and point it at the game.** Sideloadly → drop the patched IPA → your Apple ID → Start.
Trust the developer profile (and Developer Mode on iOS 16+). Launch once so the app writes
`Documents/kipas_cheat.json`. Because `tools/inject.py` sets `UIFileSharingEnabled` and
`LSSupportsOpeningDocumentsInPlace`, that file is visible in the Files app under **On My iPhone →
KIPAS FC**. Paste your names in, save, tap the `K` button → **reload json**.

Free Apple ID = 7-day signature. Re-sign, don't delete — deleting wipes the game's 3 GB of data.

---

### Runners — every Mac image at once

The `build` job is a matrix; the runner list is an input, not a hardcoded label. Default:

```
macos-14,macos-15,macos-latest
```

For every image GitHub offers, pass this in `targets`:

```
macos-latest,macos-26,macos-15,macos-14,macos-13,ubuntu-latest
```

`fail-fast: false`, so one image failing does not cancel the others. An image label that does not
exist on your plan fails in seconds with "runner not found" — that is the only way a bad list bites.
Every image produces the same IPA; pick the artifact you like. `ubuntu-latest` routes through
`Randomblock1/theos-action`, macOS images through `scripts/setup-theos.sh` (native Xcode clang +
theos's bundled ldid, nothing to install by hand).

## Route B — local build on a Mac

```bash
./build_mac.sh ~/Downloads/KIPAS_FC.ipa
```

That script installs Theos + the SDKs itself, compiles, and drops `kipas_patched.ipa` next to it.
Xcode command line tools, `git`, `curl` and `python3` are the only prerequisites.

## Route B2 — local build, manual

```bash
./scripts/setup-theos.sh                      # macOS only; Linux needs the cross toolchain
export THEOS=~/theos
make FINALPACKAGE=1
cp "$(find .theos/obj -name KipasCheat.dylib | head -n1)" build/

python3 -m pip install "lief>=0.14"
python3 tools/inject.py --ipa KIPAS_FC.ipa --dylib build/KipasCheat.dylib --out kipas_patched.ipa
```

---

## Config reference

`Documents/kipas_cheat.json`

| Key | Meaning |
|---|---|
| `assembly` | Managed assembly the game code lives in. `Assembly-CSharp.dll` for most Unity titles |
| `player_namespace` / `player_class` | The MonoBehaviour that holds the controlled player's state |
| `player_instance_field` | Static field on that class pointing at the current instance. Blank ⇒ heap scan for the klass pointer |
| `ball_namespace` / `ball_class` / `ball_instance_field` | Same, for the ball. Needed by magnet and range gating |
| `defender_class` | Optional. When set, auto dribble only fires if one is within `dribble_range` |
| `dribble_method` / `dribble_argc` | The game's own dribble or skill method, called on your player |
| `dribble_cooldown_ms` | Floor on how often it fires. Below ~250 ms animations stack and look wrong |
| `magnet_hold_dist` | Only grabs a ball already this close (metres) — stops it yanking the ball from nowhere |
| `magnet_forward` / `magnet_up` | Offset for the pinned ball position, in metres |
| `rules[]` | `{target: player\|ball, field, type: float\|int\|double\|bool\|long, mode: set\|add\|mul, value, enabled}` |
| `tick_ms` | Loop period. 50 ms is smooth; 100 ms is gentler on battery |
| `scan_max_hits` | Candidates accepted from a heap scan before it stops |

The menu's **speed mult** slider drives every rule with `mode: "mul"`, so one slider retunes speed
(and anything else you tag as multiplicative) without touching the JSON.

---

## How the pieces actually work

**Symbol binding.** `il2cpp_*` functions are still exported by `UnityFramework`, so the dylib binds
them by name with `dlsym(RTLD_DEFAULT, ...)`. dyld loads our dylib before Unity's runtime is awake,
so the engine polls for up to 60 s until the exports and a live domain appear. If a future build
strips those exports, the fallback is base + offsets from `script.json` in the dump (the resolver is
the one file you edit for that).

**Objects.** Field 0 of every managed object is its `Il2CppClass*`. That gives two ways to reach a
live object: the static singleton field (preferred), or a heap walk for 8-byte words equal to the
klass pointer, validated by `il2cpp_object_get_class` before anything is dereferenced. Every pointer
read passes `mem_readable()` first — a wrong candidate returns false, it does not crash the game.

**Field access.** Everything goes through `il2cpp_field_get_value` / `set_value` /
`static_get_value`, never hand-computed offsets. Offsets move between builds; the API does not.

**Positions.** `Transform::get_position` / `set_position` are called through their compiled
function pointers — `Vector3` is 12 bytes and comes back in `x0`/`x1` on arm64, so the cast is
`Vec3 (*)(void*)`. This is the fastest correct path and it respects the engine's own state.

**Menu.** A separate `UIWindow` at `UIWindowLevelAlert + 2` over the Unity view. Draggable button,
draggable panel, settings persisted to `NSUserDefaults` and to the JSON.

---

## Troubleshooting

| Symptom | Cause | Fix |
|---|---|---|
| App bounces on launch after install | Signature rejected, not the dylib | Re-sign; check the developer profile is trusted |
| App launches, no `K` button | Bundle id mismatch in a fork, or the overlay went under Unity's window | Confirm the filter isn't the issue (injected dylibs don't use it); raise `windowLevel` in `menu.mm` |
| Status reads `unity:0` | The `il2cpp_*` exports weren't found | Wrong container, or the build statically hid the API — switch to offset-based resolution from `script.json` |
| Status reads `unity:1 player:0` | Name is wrong or the class has no static instance field | Fill `player_instance_field`, or let the heap scan run (takes a second or two once, then cached) |
| Magnet does nothing | Ball class isn't a `MonoBehaviour` (no `get_transform`) | Point `ball_class` at the component that *holds* the ball's transform |
| Rules apply but values snap back | Server or the game recomputes that field each tick | Aim at fields the client owns: speeds, cooldowns, local skill state |
| Menu visible but nothing happens | Master switch off, or the config file failed to parse | Tap `reload json`; a parse failure leaves defaults, which have empty class names |

---

## Notes worth knowing before you play live

KIPAS FC runs real-time 1v1 on community servers. Anything the server owns — goals, match result,
rank — is not yours to write; field edits that the server recomputes get overwritten every tick.
Local movement, animation state and skill invocation are client-side and that is exactly where these
features sit. A cooldown under ~250 ms or a speed multiplier over ~1.4 is the difference between
"feels fast" and "obvious on a replay". Reads and writes are all in-process; there is no injection
into the network layer.

---

## Verification status

Verified in this workspace: the engine sources compile clean (`g++ -std=c++17 -Wall -Wextra`), the
injector was run end-to-end on a synthetic IPA (`test/make_fake_ipa.py`) with `LC_LOAD_DYLIB` and
the Info.plist patch confirmed present in the repacked bundle, the dump filter and both workflow
YAMLs parse, `build_mac.sh` and `scripts/setup-theos.sh` pass `bash -n` (and the macOS guard refuses
to run on Linux instead of half-installing), the matrix expansion step was exercised with an empty
and a populated runner list, and the config template is valid JSON.

Not verified here, by nature: the Theos build for iOS arm64 and anything that needs the real
`UnityFramework` binary — starting with the class and field names, which do not exist until you run
`dump-il2cpp` on your IPA.
