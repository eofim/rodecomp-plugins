"""Test IncrViewID plugin pattern recognition and verification against Ragexe.exe.

python scripts/test_incr_view_id.py
"""
import struct
import sys
from pathlib import Path
import pefile

ROOT = Path(__file__).resolve().parent.parent
BUILD_EXE = ROOT / "build" / "exe" / "Ragexe.exe"
if not BUILD_EXE.exists():
    BUILD_EXE = ROOT.parent / "rodecomp" / "build" / "exe" / "Ragexe.exe"


def test_patterns():
    if not BUILD_EXE.exists():
        print(f"Skipping test: {BUILD_EXE} does not exist yet.")
        return 0

    data = BUILD_EXE.read_bytes()
    pe = pefile.PE(data=data)
    image_base = pe.OPTIONAL_HEADER.ImageBase

    str_name = b"ReqAccName\x00"
    str_pos = data.find(str_name)
    assert str_pos != -1, "ReqAccName string not found in Ragexe.exe"
    str_rva = pe.get_rva_from_offset(str_pos)
    str_va = image_base + str_rva

    push_bytes = b"\x68" + struct.pack("<I", str_va)
    push_pos = data.find(push_bytes)
    assert push_pos != -1, "PUSH ReqAccName instruction not found in Ragexe.exe"
    push_va = image_base + pe.get_rva_from_offset(push_pos)

    # Window [-0x100, +0x100]
    window = data[push_pos - 0x100 : push_pos + 0x100]
    matches = []
    for i in range(len(window) - 3):
        val = struct.unpack("<I", window[i : i + 4])[0]
        if val == 3000:
            rel = i - 0x100
            va = push_va + rel
            preceding = window[max(0, i - 2) : i]
            # Verify valid opcode
            is_push = (i >= 1 and window[i - 1] == 0x68)
            is_cmp = (i >= 2 and window[i - 2] == 0x81)
            assert is_push or is_cmp, f"Unexpected instruction at VA 0x{va:08X}"
            matches.append((va, rel, preceding, "PUSH" if is_push else "CMP"))

    assert len(matches) == 2, f"Expected exactly 2 limit sites, found {len(matches)}"
    print(f"[OK] IncrViewID verification passed against {BUILD_EXE.name}:")
    print(f"     ReqAccName VA: 0x{str_va:08X}")
    print(f"     PUSH ReqAccName VA: 0x{push_va:08X}")
    for va, rel, prec, kind in matches:
        print(f"     - {kind} 3000 site at VA 0x{va:08X} (relative {rel:+d} B, opcode {prec.hex()})")
    return 0


if __name__ == "__main__":
    sys.exit(test_patterns())
