# KIPAS cheat — the only three steps

Everything else is automated in GitHub Actions.

## 1. Put the project in the repo (only when the code changes)

Upload the zip to the repo root, delete the old one. That is the only file the workflow reads.

## 2. Run the build — defaults are already correct

Actions → **kipas** → Run workflow:

```
mode      patched-ipa          <- already the default
ipa_url   (leave alone)        <- already points at the current game IPA
targets   (leave alone)        <- patched-ipa runs on one runner by design
```

The runner downloads the current game IPA, builds the dylib, injects it, verifies the load
command, prints the sha256 and uploads the finished IPA. No dylib upload, no manual patching.

## 3. Install

Download the artifact `kipas-patched-ipa-<runner>` from the finished run → KSign → sign → install.

KSign settings that matter:

```
Sign all binaries/frameworks   ON
Remove injected dylibs         OFF
```

## On device

```
K button        the menu
K → hooks       dumps the hook table to Documents/kipas_cheat.log
K → probe       walks memory for the engine's tuning keys (20 s budget)
K → reload json re-reads kipas_cheat.json after editing it in Files
```

Log files live in Files → On My iPad → KIPAS FC → `kipas_cheat.log` (rotates to `.old`).

## When something must be checked locally

```
cd kipas-cheat && bash scripts/verify.sh
```
