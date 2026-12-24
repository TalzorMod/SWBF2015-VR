#!/usr/bin/env python3
"""Analyze a live SWBF2015 RAM dump for .xpdata code, Frostbite TypeInfo, and singletons."""

import argparse
import collections
import json
import math
import re
import struct
from pathlib import Path

TYPEINFO_CLASSES = [
    "WorldRenderSettings",
    "WorldRenderSettingsBase",
    "GameRenderSettings",
    "GlobalPostProcessSettings",
    "BaseDisplaySettings",
    "DxDisplaySettings",
    "UISettings",
    "VRSettings",
    "FirstPersonCameraData",
    "FPSCameraData",
    "VehicleCameraData",
]

KNOWN_SINGLETONS = [
    ("SettingsManager*", 0x142A4EA00, "Global settings manager pointer"),
    ("SettingsManager::getSettingsObject", 0x143363EE0, "rcx=SettingsManager*, rdx=ClassInfo*"),
    ("GameRenderer*", 0x142C390E8, "vtable +0x80=getSettings, +0x90=getRenderView"),
    ("DxRenderer*", 0x142C39020, "Global DxRenderer pointer"),
    ("GameRenderSettings*", 0x14281C858, "Cached GameRenderSettings singleton"),
    ("WorldRenderSettings*", 0x142AEF508, "Cached WorldRenderSettings singleton"),
    ("UISettings*", 0x14281C8E0, "Cached UISettings singleton"),
]


def shannon_entropy(data: bytes) -> float:
    if not data:
        return 0.0
    counts = collections.Counter(data)
    total = len(data)
    ent = 0.0
    for c in counts.values():
        p = c / total
        ent -= p * math.log2(p)
    return ent


def u64(data: bytes, base: int, va: int) -> int:
    rva = va - base
    if 0 <= rva <= len(data) - 8:
        return struct.unpack_from("<Q", data, rva)[0]
    return 0


def u16(data: bytes, base: int, va: int) -> int:
    rva = va - base
    if 0 <= rva <= len(data) - 2:
        return struct.unpack_from("<H", data, rva)[0]
    return 0


def cstr(data: bytes, base: int, va: int, max_len: int = 96) -> str | None:
    rva = va - base
    if rva < 0 or rva >= len(data):
        return None
    end = data.find(b"\x00", rva, min(len(data), rva + max_len))
    if end <= rva:
        return None
    raw = data[rva:end]
    if all(32 <= b < 127 for b in raw):
        return raw.decode("ascii")
    return None


def find_class_info(data: bytes, base: int, name: str) -> int | None:
    needle = name.encode("ascii") + b"\x00"
    str_pos = data.find(needle, 0x1F25000, 0x279A000)
    if str_pos == -1:
        return None
    str_va = base + str_pos
    td_pos = data.find(struct.pack("<Q", str_va), 0x2F57000, 0x3072000)
    if td_pos == -1:
        return None
    td_va = base + td_pos
    ci_pos = data.find(struct.pack("<Q", td_va), 0x2F57000, 0x3072000)
    if ci_pos == -1:
        return None
    return base + ci_pos


def extract_class_fields(data: bytes, base: int, ci_va: int) -> tuple[int, str | None, list[tuple[int, str, str]]]:
    td = u64(data, base, ci_va)
    total_size = u16(data, base, td + 0x0A)
    field_count = u16(data, base, td + 0x1A)
    super_ci = u64(data, base, td + 0x20)
    fields_ptr = u64(data, base, td + 0x30)
    super_name = cstr(data, base, u64(data, base, u64(data, base, super_ci))) if base <= super_ci < base + len(data) else None
    fields: list[tuple[int, str, str]] = []
    if base <= fields_ptr < base + len(data) and 0 < field_count < 1000:
        for stride in (0x20, 0x18):
            n0 = cstr(data, base, u64(data, base, fields_ptr))
            n1 = cstr(data, base, u64(data, base, fields_ptr + stride)) if field_count > 1 else n0
            if n0 and n1:
                for i in range(field_count):
                    fa = fields_ptr + i * stride
                    fname = cstr(data, base, u64(data, base, fa))
                    foff = u16(data, base, fa + 0x0A)
                    ft_ci = u64(data, base, fa + 0x10)
                    ftname = cstr(data, base, u64(data, base, u64(data, base, ft_ci))) if base <= ft_ci < base + len(data) else None
                    if fname:
                        fields.append((foff, ftname or "?", fname))
                break
    return total_size, super_name, fields


def find_rip_xrefs_fast(data: bytes, base: int, code_start: int, code_end: int, targets: dict[int, str]) -> dict[int, list[int]]:
    hits = {k: [] for k in targets}
    prefixes = [
        b"\x48\x8d\x05", b"\x48\x8d\x0d", b"\x48\x8d\x15", b"\x48\x8d\x1d",
        b"\x48\x8d\x2d", b"\x48\x8d\x35", b"\x48\x8d\x3d",
        b"\x4c\x8d\x05", b"\x4c\x8d\x0d", b"\x4c\x8d\x15", b"\x4c\x8d\x1d",
        b"\x4c\x8d\x25", b"\x4c\x8d\x2d", b"\x4c\x8d\x35", b"\x4c\x8d\x3d",
        b"\x48\x8b\x05", b"\x48\x8b\x0d", b"\x48\x8b\x15", b"\x48\x8b\x1d",
        b"\x48\x8b\x2d", b"\x48\x8b\x35", b"\x48\x8b\x3d",
        b"\x4c\x8b\x05", b"\x4c\x8b\x0d", b"\x4c\x8b\x15", b"\x4c\x8b\x1d",
        b"\x4c\x8b\x25", b"\x4c\x8b\x2d", b"\x4c\x8b\x35", b"\x4c\x8b\x3d",
    ]
    for pref in prefixes:
        pos = data.find(pref, code_start, code_end)
        while pos != -1:
            disp = struct.unpack_from("<i", data, pos + 3)[0]
            tgt = base + pos + 7 + disp
            if tgt in hits:
                hits[tgt].append(base + pos)
            pos = data.find(pref, pos + 1, code_end)
    for k in hits:
        hits[k].sort()
    return hits


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Analyze SWBF2015 live memory dump (.bin + .meta.json) for Milestone 2 VR hooks."
    )
    parser.add_argument("bin_path", type=Path, help="Path to swbf2015_mem.bin")
    parser.add_argument(
        "--out",
        type=Path,
        default=Path(__file__).resolve().parent.parent / "re" / "swbf2015_symbols.md",
        help="Output markdown report path",
    )
    args = parser.parse_args()

    if not args.bin_path.exists():
        print(f"ERROR: Dump file not found: {args.bin_path}")
        return 1

    meta_path = args.bin_path.with_suffix(".meta.json")
    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}

    data = args.bin_path.read_bytes()
    base = int(meta.get("image_base", "0x140000000"), 16)
    sections = meta.get("sections", [])

    xp_sec = next((s for s in sections if s["name"] == ".xpdata"), None)
    xp_start = int(xp_sec["va"], 16) if xp_sec else 0x3111000
    xp_end = xp_start + (int(xp_sec["vsize"]) if xp_sec else 0x5F44000)

    print(f"Loaded {args.bin_path} ({len(data)} bytes), base=0x{base:X}, .xpdata=0x{xp_start:X}..0x{xp_end:X}")

    lines = [
        "# SWBF 2015 Runtime Memory Analysis (`swbf2015_symbols.md`)",
        "",
        f"- **Image Base:** `0x{base:X}` (NO ASLR)",
        f"- **Timestamp:** `{meta.get('timestamp', 'unknown')}`",
        f"- **Dump Size:** `{len(data)}` bytes (`{meta.get('readable_pages', '?')}/{meta.get('total_pages', '?')}` pages)",
        "",
        "## Sections",
        "",
        "| Name | VA | VSize | Non-Zero | Entropy |",
        "| --- | --- | --- | --- | --- |",
    ]
    for s in sections:
        lines.append(f"| `{s['name']}` | `{s['va']}` | `{s['vsize']}` | `{s.get('non_zero', 0)}` | `{s.get('entropy', 0):.3f}` |")

    lines += [
        "",
        "## Verified Global Singletons & Functions",
        "",
        "| Name | Address | Live Ptr Value | Notes |",
        "| --- | --- | --- | --- |",
    ]
    for name, va, note in KNOWN_SINGLETONS:
        val = u64(data, base, va)
        lines.append(f"| `{name}` | `0x{va:X}` | `0x{val:X}` | {note} |")

    # Scan xrefs in .xpdata for GameRenderer, DxRenderer, Settings globals
    xref_targets = {
        0x142C390E8: "GameRenderer*",
        0x142C39020: "DxRenderer*",
        0x14281C858: "GameRenderSettings*",
        0x142AEF508: "WorldRenderSettings*",
        0x14281C8E0: "UISettings*",
    }
    xrefs = find_rip_xrefs_fast(data, base, xp_start, xp_end, xref_targets)

    lines += ["", "## `.xpdata` Singleton Xrefs", ""]
    for tva, tname in xref_targets.items():
        lst = xrefs[tva]
        sample = ", ".join(f"`0x{x:X}`" for x in lst[:12])
        lines.append(f"- **`{tname}` (`0x{tva:X}`)**: `{len(lst)}` reads — {sample}")

    lines += ["", "## Frostbite 3 `TypeInfo` / `FieldInfo` Layouts", ""]
    for cls in TYPEINFO_CLASSES:
        ci = find_class_info(data, base, cls)
        if ci is None:
            lines.append(f"### `{cls}` *(not found)*")
            continue
        sz, sup, fields = extract_class_fields(data, base, ci)
        lines.append(f"### `{cls}` (`CI=0x{ci:X}`, `size=0x{sz:X}`, `super={sup}`, `fields={len(fields)}`)")
        lines.append("")
        lines.append("| Offset | Type | Name |")
        lines.append("| --- | --- | --- |")
        for foff, ftname, fname in sorted(fields, key=lambda x: x[0]):
            lines.append(f"| `+0x{foff:04X}` | `{ftname}` | `{fname}` |")
        lines.append("")

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote report to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
