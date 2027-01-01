#!/usr/bin/env python3
"""Inject KipasCheat.dylib into an already-decrypted IPA.

Pipeline: unpack -> drop the dylib into .app/Frameworks -> add LC_LOAD_DYLIB to the main
executable -> strip the stale code signature -> enable Files-app visibility for the config
JSON -> repack. The result is unsigned; Sideloadly / ESign / AltStore sign it on install.

usage:
  python3 tools/inject.py --ipa KIPAS_FC.ipa --dylib build/KipasCheat.dylib --out kipas_patched.ipa
"""

import argparse
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import zipfile

DYLIB_NAME = "KipasCheat.dylib"
LOAD_PATH = f"@executable_path/Frameworks/{DYLIB_NAME}"


def die(msg):
    print(f"[-] {msg}", file=sys.stderr)
    sys.exit(1)


def find_app(root):
    payload = os.path.join(root, "Payload")
    if not os.path.isdir(payload):
        die("no Payload/ directory — that file is not an IPA")
    for entry in sorted(os.listdir(payload)):
        if entry.endswith(".app"):
            return os.path.join(payload, entry)
    die("no .app bundle inside Payload/")
    return None


def unzip(ipa, dest):
    with zipfile.ZipFile(ipa) as zf:
        bad = zf.testzip()
        if bad:
            die(f"corrupt entry in IPA: {bad}")
        for info in zf.infolist():
            target = os.path.join(dest, info.filename)
            if not os.path.abspath(target).startswith(os.path.abspath(dest)):
                die(f"path traversal in IPA: {info.filename}")
            zf.extract(info, dest)
            mode = info.external_attr >> 16
            if mode:
                os.chmod(target, mode)


def patch_info_plist(app):
    plist_path = os.path.join(app, "Info.plist")
    with open(plist_path, "rb") as fh:
        fmt = plistlib.FMT_BINARY if fh.read(8) == b"bplist00" else plistlib.FMT_XML
    with open(plist_path, "rb") as fh:
        info = plistlib.load(fh, fmt=fmt)
    # Config lives in Documents/kipas_cheat.json — expose it so it can be edited on-device.
    info["UIFileSharingEnabled"] = True
    info["LSSupportsOpeningDocumentsInPlace"] = True
    with open(plist_path, "wb") as fh:
        plistlib.dump(info, fh, fmt=fmt)
    print(f"[+] Info.plist patched — bundle {info.get('CFBundleIdentifier')} v{info.get('CFBundleShortVersionString')}")


def patch_binary(exe_path, framework_dir):
    import lief

    binary = lief.parse(exe_path)
    if binary is None:
        die(f"LIEF could not parse {exe_path}")

    slices = list(binary) if isinstance(binary, lief.MachO.FatBinary) else [binary]
    if not slices:
        die("empty Mach-O")

    for sl in slices:
        cpu = getattr(sl.header, "cpu_type", None)
        if sl.has_encryption_info and sl.encryption_info.crypt_id != 0:
            die(f"slice {cpu} is still App Store-encrypted (cryptid={sl.encryption_info.crypt_id}). "
                "Decrypt the IPA first (a dump from a device, not the store copy).")
        existing = [c.name for c in sl.libraries]
        if LOAD_PATH not in existing:
            sl.add_library(LOAD_PATH)
            print(f"[+] LC_LOAD_DYLIB {LOAD_PATH} added to slice {cpu}")
        # Strip the stale signature so the sideloader signs a clean binary. Unsigned inputs
        # are fine — LIEF just reports "No signature found" and we move on.
        if getattr(sl, "has_code_signature", True):
            sl.remove_signature()

    binary.write(exe_path)
    # LIEF truncates a fat binary to its first slice if we are not careful — re-check count.
    check = lief.parse(exe_path)
    check_slices = list(check) if isinstance(check, lief.MachO.FatBinary) else [check]
    if len(check_slices) != len(slices):
        die("slice count changed during write — aborting rather than shipping a broken binary")
    if LOAD_PATH not in [c.name for c in check_slices[0].libraries]:
        die("load command did not stick")
    print(f"[+] load command verified in {os.path.basename(exe_path)}")


def repack(workdir, out):
    if os.path.exists(out):
        os.remove(out)
    with tempfile.TemporaryDirectory() as tmp:
        staged = os.path.join(tmp, "Payload")
        shutil.copytree(os.path.join(workdir, "Payload"), staged, symlinks=True)
        subprocess.run(["zip", "-qry", os.path.abspath(out), "Payload"], cwd=tmp, check=True)
    return out


def main():
    global LOAD_PATH
    ap = argparse.ArgumentParser()
    ap.add_argument("--ipa", required=True, help="decrypted source IPA")
    ap.add_argument("--dylib", required=True, help="compiled KipasCheat.dylib")
    ap.add_argument("--out", default="kipas_patched.ipa")
    ap.add_argument("--dylib-path", default=LOAD_PATH, help="override the LC_LOAD_DYLIB path")
    args = ap.parse_args()

    if not os.path.isfile(args.dylib):
        die(f"missing dylib: {args.dylib}")

    LOAD_PATH = args.dylib_path

    with tempfile.TemporaryDirectory() as work:
        unzip(args.ipa, work)
        app = find_app(work)
        exe_name = os.path.splitext(os.path.basename(app))[0]
        exe_path = os.path.join(app, exe_name)
        if not os.path.isfile(exe_path):
            die(f"main executable {exe_name} not found in {os.path.basename(app)}")

        frameworks = os.path.join(app, "Frameworks")
        os.makedirs(frameworks, exist_ok=True)
        shutil.copy2(args.dylib, os.path.join(frameworks, DYLIB_NAME))
        os.chmod(os.path.join(frameworks, DYLIB_NAME), 0o755)
        print(f"[+] {DYLIB_NAME} -> {os.path.relpath(frameworks, work)}")

        patch_info_plist(app)
        patch_binary(exe_path, frameworks)
        out = repack(work, args.out)

    size = os.path.getsize(out) / (1024 * 1024)
    print(f"[+] wrote {out} ({size:.1f} MB) — unsigned, sign it with Sideloadly/ESign")


if __name__ == "__main__":
    main()
