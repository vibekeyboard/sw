#!/usr/bin/env python3
"""Write gift info to the Vibe Keyboard gift flash partition."""
import argparse, subprocess, sys, tempfile, os

GIFT_OFFSET = 0x3FF000
GIFT_SIZE   = 32

def main():
    p = argparse.ArgumentParser(description="Write gift partition")
    p.add_argument("name", help="Recipient name (max 31 bytes UTF-8)")
    p.add_argument("--port", default="/dev/cu.usbserial-5B0B0251311")
    p.add_argument("--clear", action="store_true", help="Clear gift mode")
    args = p.parse_args()

    buf = bytearray(GIFT_SIZE)
    if not args.clear:
        name_bytes = args.name.encode("utf-8")[:31]
        buf[0] = 0x01
        buf[1:1+len(name_bytes)] = name_bytes
    # else: buf is all zeros -> disabled

    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(buf)
        tmp = f.name
    try:
        subprocess.run([
            "esptool.py", "--port", args.port,
            "write_flash", hex(GIFT_OFFSET), tmp
        ], check=True)
    finally:
        os.unlink(tmp)
    if args.clear:
        print("Gift mode cleared.")
    else:
        print(f"Gift written: Special gift for {args.name}")

if __name__ == "__main__":
    main()
