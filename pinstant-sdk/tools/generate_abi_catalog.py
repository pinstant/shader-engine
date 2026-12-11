#!/usr/bin/env python3
"""Generate the exact function table reference from the public ABI header."""
from pathlib import Path
import re
import sys
ROOT = Path(__file__).resolve().parents[1]
def render():
    source = (ROOT / "include/pinstant/pin_abi.h").read_text(encoding="utf-8")
    table = source.split("struct pin_abi {", 1)[1].split("\n};", 1)[0]
    table = re.sub(r"/\*.*?\*/|//[^\n]*", "", table, flags=re.S)
    declarations = [" ".join(x.split()) + ";" for x in table.split(";") if "(*" in x]
    out = ["# Complete ABI function table", "", "Generated from [pin_abi.h](../include/pinstant/pin_abi.h). The header is authoritative. The table begins with four 32-bit metadata fields; AArch64 function slots are eight bytes. The full header defines the data layouts, permissions and errors. Prefer SDK wrappers and feature detection; extension tables are separately defined in their public headers.", "", "Do not reorder the table. See [versioning](versioning.md).", "", "| Slot | Byte offset | Declaration |", "|---:|---:|---|"]
    for i, declaration in enumerate(declarations):
        out.append(f"| {i} | {16+8*i} | `{declaration}` |")
    return "\n".join(out)+"\n"
p = ROOT / "docs/abi-catalog.md"
value = render()
if "--check" in sys.argv:
    sys.exit(0 if p.read_text(encoding="utf-8") == value else 1)
p.write_text(value, encoding="utf-8")
