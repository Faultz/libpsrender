#!/usr/bin/env python3
"""
Minimal PS5 SPRX ABI version spoofer
Changes only the EI_ABIVERSION byte in the ELF header.
Usage:
    python3 abi_spoof.py yourfile.sprx # sets to 3 (default)
    python3 abi_spoof.py yourfile.sprx --abi 4 # sets to 4
    python3 abi_spoof.py yourfile.sprx -a 2 # sets to 2 (short flag)
"""
import sys
import argparse
from pathlib import Path

def find_elf_start(data: bytes) -> int:
    magic = b"\x7fELF"
    pos = data.find(magic)
    if pos == -1:
        raise ValueError("ELF magic \\x7fELF not found in the file")
    return pos

def main():
    parser = argparse.ArgumentParser(description="Change EI_ABIVERSION in PS5 SPRX file")
    parser.add_argument("file", help="The .sprx file to modify")
    parser.add_argument("--abi", "-a", type=int, default=3,
                        help="ABI version to set (0-255), default: 3")
    args = parser.parse_args()

    if not (0 <= args.abi <= 255):
        print("Error: ABI version must be between 0 and 255")
        sys.exit(1)

    path = Path(args.file)
    if not path.is_file():
        print(f"Error: File not found: {path}")
        sys.exit(1)

    print(f"File: {path}")
    print(f"Setting EI_ABIVERSION to {args.abi}")   # ← Changed: no Unicode arrow

    data = bytearray(path.read_bytes())
    try:
        elf_off = find_elf_start(data)
    except ValueError as e:
        print("Error:", e)
        sys.exit(1)

    abi_pos = elf_off + 8  # EI_ABIVERSION is byte 8 in the ELF ident array
    if abi_pos >= len(data):
        print("Error: File is too short — cannot reach ABI position")
        sys.exit(1)

    old_abi = data[abi_pos]
    data[abi_pos] = args.abi
    print(f"Changed ABI: {old_abi} -> {args.abi} (offset 0x{abi_pos:x})")

    # Output filename: originalname_abiX.sprx
    out_name = f"{path.stem}_abi{args.abi}{path.suffix}"
    out_path = path.with_name(out_name)
    out_path.write_bytes(data)

    print(f"Saved as: {out_path}")
    print(f"Size: {len(data):,} bytes")

if __name__ == "__main__":
    main()