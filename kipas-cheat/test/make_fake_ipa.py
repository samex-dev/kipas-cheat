#!/usr/bin/env python3
"""Builds a throwaway IPA with a minimal arm64 Mach-O so tools/inject.py can be exercised
without a real game binary. Layout-shape only — it is not runnable, it exists to prove the
load-command injection path works before you spend a 119 MB round trip on Actions.
"""

import os
import plistlib
import struct
import sys
import zipfile

MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_ARM64 = 0x0100000C
MH_EXECUTE = 2
LC_SEGMENT_64 = 0x19


def macho_arm64():
    # LC_SEGMENT_64 __TEXT with zero sections: 72 bytes, no payload.
    seg = struct.pack(
        "<II16sQQQQIIII",
        LC_SEGMENT_64,
        72,
        b"__TEXT".ljust(16, b"\0"),
        0x100000000,
        0x4000,
        0,
        0x4000,
        5,
        5,
        0,
        0,
    )
    hdr = struct.pack("<IiiIIIII", MH_MAGIC_64, CPU_TYPE_ARM64, 0, MH_EXECUTE, 1, len(seg), 0, 0)
    return hdr + seg + b"\0" * (0x4000 - len(hdr) - len(seg))


def main(out_ipa="test/fake.ipa", bundle="com.kipas.localbeta", exe_name="KIPAS_FC"):
    staging = "test/_stage"
    app = os.path.join(staging, "Payload", f"{exe_name}.app")
    os.makedirs(os.path.join(app, "Frameworks"), exist_ok=True)

    with open(os.path.join(app, exe_name), "wb") as fh:
        fh.write(macho_arm64())
    os.chmod(os.path.join(app, exe_name), 0o755)

    info = {
        "CFBundleIdentifier": bundle,
        "CFBundleExecutable": exe_name,
        "CFBundleName": "KIPAS FC",
        "CFBundleShortVersionString": "28.1.01",
        "CFBundleVersion": "40264",
        "MinimumOSVersion": "15.0",
    }
    with open(os.path.join(app, "Info.plist"), "wb") as fh:
        plistlib.dump(info, fh, fmt=plistlib.FMT_BINARY)

    with open(os.path.join(staging, "Payload", f"{exe_name}.app", "Frameworks", "UnityFramework.framework-placeholder"), "w") as fh:
        fh.write("placeholder\n")

    with zipfile.ZipFile(out_ipa, "w", zipfile.ZIP_DEFLATED) as zf:
        for root, _, files in os.walk(staging):
            for f in files:
                full = os.path.join(root, f)
                zf.write(full, os.path.relpath(full, staging))
    print(f"wrote {out_ipa}")


if __name__ == "__main__":
    main(*sys.argv[1:])
