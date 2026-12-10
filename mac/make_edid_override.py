#!/usr/bin/env python3
"""Build a macOS display override that makes the Rift CV1 usable as a normal display.

macOS treats displays that identify as the Rift (manufacturer "OVR", product 0x0004) as VR
headsets and keeps them off the desktop. This reads the headset's EDID from the I/O registry
(the headset's HDMI must be connected), changes only the manufacturer/product ID and the screen
size, keeps the 2160x1200 @ 90 Hz timing untouched, and writes an override file named after the
headset's original IDs, which is how macOS finds it.

Usage: python3 make_edid_override.py <output_dir>
Writes <output_dir>/DisplayVendorID-3ed2/DisplayProductID-4 plus the original and patched EDID
as hex. Installing it into /Library/Displays/... is done by nvg.sh (needs sudo).
"""
import os
import plistlib
import re
import subprocess
import sys

RIFT_VENDOR = 0x3ED2   # "OVR"
RIFT_PRODUCT = 0x0004


def pnp_id(code):
    """Three-letter EDID manufacturer code -> 16-bit big-endian value."""
    return ((ord(code[0]) - 64) << 10) | ((ord(code[1]) - 64) << 5) | (ord(code[2]) - 64)


def find_rift_edid():
    out = subprocess.run(["ioreg", "-lw0"], capture_output=True, text=True).stdout
    for hexstr in re.findall(r'"EDID" = <([0-9a-f]+)>', out):
        edid = bytes.fromhex(hexstr)
        if len(edid) >= 128 and edid[:8] == bytes.fromhex("00ffffffffffff00"):
            vendor = (edid[8] << 8) | edid[9]
            product = edid[10] | (edid[11] << 8)
            if vendor == RIFT_VENDOR and product == RIFT_PRODUCT:
                return edid
    return None


def patch(edid):
    e = bytearray(edid)
    v = pnp_id("NVG")                # neutral manufacturer ID instead of OVR
    e[8], e[9] = v >> 8, v & 0xFF
    e[10], e[11] = 0x60, 0x21        # product 0x2160
    e[21], e[22] = 12, 7             # screen size 12 x 7 cm instead of 0 x 0
    e[127] = (-sum(e[:127])) & 0xFF  # base block checksum
    assert sum(e[:128]) % 256 == 0
    return bytes(e)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out_dir = sys.argv[1]
    edid = find_rift_edid()
    if edid is None:
        sys.exit("Rift EDID not found: is the headset's HDMI cable plugged into this Mac?")
    patched = patch(edid)
    changed = [i for i in range(len(edid)) if edid[i] != patched[i]]

    folder = os.path.join(out_dir, "DisplayVendorID-%x" % RIFT_VENDOR)
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "DisplayProductID-%x" % RIFT_PRODUCT), "wb") as f:
        plistlib.dump({
            "DisplayProductName": "Rift NVG",
            "DisplayVendorID": RIFT_VENDOR,
            "DisplayProductID": RIFT_PRODUCT,
            "IODisplayEDID": patched,
            "IODisplayEDIDOriginal": patched,
        }, f)
    with open(os.path.join(out_dir, "rift_original_edid.hex"), "w") as f:
        f.write(edid.hex() + "\n")
    with open(os.path.join(out_dir, "rift_patched_edid.hex"), "w") as f:
        f.write(patched.hex() + "\n")
    print("Patched EDID written (changed bytes %s) to %s" % (changed, folder))


if __name__ == "__main__":
    main()
