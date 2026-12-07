#!/usr/bin/env python3
"""Normalize a validated ELF64 PT_DYNAMIC segment after GNU strip."""
from __future__ import annotations

import os
import stat
import struct
import sys
import tempfile
from pathlib import Path

ELF_HEADER = struct.Struct("<16sHHIQQQIHHHHHH")
PROGRAM_HEADER = struct.Struct("<IIQQQQQQ")
SECTION_HEADER = struct.Struct("<IIQQQQIIQQ")
DYNAMIC_ENTRY = struct.Struct("<qQ")
PT_DYNAMIC = 2
SHT_DYNAMIC = 6
SHF_ALLOC = 0x2


class ElfNormalizationError(ValueError):
    """The input does not contain one safely normalizable dynamic segment."""


def _checked_range(offset: int, size: int, limit: int, label: str) -> None:
    if offset < 0 or size < 0 or offset > limit or size > limit - offset:
        raise ElfNormalizationError(f"{label} lies outside the ELF file")


def normalize_elf(data: bytes | bytearray | memoryview) -> tuple[bytes, dict[str, int]]:
    """Return a copy with PT_DYNAMIC sizes set to its matching SHT_DYNAMIC size.

    This is permitted only when one well-formed ELF64 little-endian dynamic
    section and one PT_DYNAMIC segment have matching file/virtual starts, the
    segment covers the whole section, and the dynamic table terminates cleanly.
    """
    raw = bytes(data)
    if len(raw) < ELF_HEADER.size:
        raise ElfNormalizationError("ELF header is truncated")
    try:
        header = ELF_HEADER.unpack_from(raw)
    except struct.error as exc:
        raise ElfNormalizationError("ELF header is malformed") from exc

    ident = header[0]
    if ident[:4] != b"\x7fELF" or ident[4] != 2 or ident[5] != 1 or ident[6] != 1:
        raise ElfNormalizationError("expected a little-endian ELF64 file")
    if header[1] not in (2, 3):
        raise ElfNormalizationError("expected an executable or PIE ELF")

    phoff, shoff = header[5], header[6]
    ehsize, phentsize, phnum = header[8], header[9], header[10]
    shentsize, shnum = header[11], header[12]
    if ehsize != ELF_HEADER.size:
        raise ElfNormalizationError("unexpected ELF header size")
    if phentsize != PROGRAM_HEADER.size or shentsize != SECTION_HEADER.size:
        raise ElfNormalizationError("unsupported program/section header entry size")
    if not phnum or not shnum:
        raise ElfNormalizationError("ELF has no program or section headers")
    header_ranges = [(0, ehsize), (phoff, phentsize * phnum),
                     (shoff, shentsize * shnum)]
    _checked_range(phoff, phentsize * phnum, len(raw), "program header table")
    _checked_range(shoff, shentsize * shnum, len(raw), "section header table")
    ordered = sorted(header_ranges)
    if any(start + size > next_start
           for (start, size), (next_start, _) in zip(ordered, ordered[1:])):
        raise ElfNormalizationError("ELF metadata tables overlap")

    dynamic_phdrs = []
    for i in range(phnum):
        pos = phoff + i * phentsize
        ph = PROGRAM_HEADER.unpack_from(raw, pos)
        if ph[0] == PT_DYNAMIC:
            dynamic_phdrs.append((i, pos, ph))
    if len(dynamic_phdrs) != 1:
        raise ElfNormalizationError("expected exactly one PT_DYNAMIC program header")

    dynamic_sections = []
    for i in range(shnum):
        pos = shoff + i * shentsize
        section = SECTION_HEADER.unpack_from(raw, pos)
        if section[1] == SHT_DYNAMIC:
            dynamic_sections.append((i, pos, section))
    if len(dynamic_sections) != 1:
        raise ElfNormalizationError("expected exactly one SHT_DYNAMIC section")

    _, phpos, ph = dynamic_phdrs[0]
    _, _, section = dynamic_sections[0]
    p_offset, p_vaddr, p_filesz, p_memsz, p_align = ph[2], ph[3], ph[5], ph[6], ph[7]
    sh_flags, sh_addr, sh_offset, sh_size, sh_entsize = section[2], section[3], section[4], section[5], section[9]

    if not (sh_flags & SHF_ALLOC):
        raise ElfNormalizationError("SHT_DYNAMIC is not allocated")
    if sh_offset != p_offset or sh_addr != p_vaddr:
        raise ElfNormalizationError("PT_DYNAMIC and SHT_DYNAMIC starts do not match")
    if sh_size == 0 or sh_entsize != DYNAMIC_ENTRY.size or sh_size % sh_entsize:
        raise ElfNormalizationError("SHT_DYNAMIC has an invalid entry table")
    _checked_range(sh_offset, sh_size, len(raw), "SHT_DYNAMIC")
    if any(sh_offset < start + size and start < sh_offset + sh_size
           for start, size in header_ranges):
        raise ElfNormalizationError("SHT_DYNAMIC overlaps ELF metadata tables")
    _checked_range(p_offset, p_filesz, len(raw), "PT_DYNAMIC file range")
    if p_filesz < sh_size or p_memsz < sh_size:
        raise ElfNormalizationError("PT_DYNAMIC is shorter than SHT_DYNAMIC")
    if p_align > 1 and p_offset % p_align != p_vaddr % p_align:
        raise ElfNormalizationError("PT_DYNAMIC alignment is inconsistent")
    if p_vaddr + p_memsz > 0xFFFFFFFFFFFFFFFF:
        raise ElfNormalizationError("PT_DYNAMIC virtual range overflows")

    terminated = False
    for pos in range(sh_offset, sh_offset + sh_size, sh_entsize):
        tag, _ = DYNAMIC_ENTRY.unpack_from(raw, pos)
        if tag == 0:
            terminated = True
        elif terminated:
            raise ElfNormalizationError("SHT_DYNAMIC has an entry after DT_NULL")
    if not terminated:
        raise ElfNormalizationError("SHT_DYNAMIC is missing DT_NULL")

    out = bytearray(raw)
    struct.pack_into("<QQ", out, phpos + 32, sh_size, sh_size)
    details = {
        "old_filesz": p_filesz,
        "old_memsz": p_memsz,
        "section_size": sh_size,
        "program_header_offset": phpos,
    }
    return bytes(out), details


def normalize_file(path: Path) -> dict[str, int]:
    original = path.read_bytes()
    normalized, details = normalize_elf(original)
    if normalized == original:
        return details

    temp_path: str | None = None
    try:
        with tempfile.NamedTemporaryFile(prefix=path.name + ".", suffix=".tmp",
                                         dir=str(path.parent), delete=False) as temp:
            temp_path = temp.name
            temp.write(normalized)
            temp.flush()
            os.fsync(temp.fileno())
        os.chmod(temp_path, stat.S_IMODE(path.stat().st_mode))
        os.replace(temp_path, path)
        temp_path = None
    finally:
        if temp_path is not None:
            try:
                os.unlink(temp_path)
            except FileNotFoundError:
                pass
    return details


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if len(args) != 1:
        print(f"usage: {Path(sys.argv[0]).name} <ELF>", file=sys.stderr)
        return 2
    path = Path(args[0])
    try:
        details = normalize_file(path)
    except (ElfNormalizationError, OSError) as exc:
        print(f"normalize PT_DYNAMIC: {exc}", file=sys.stderr)
        return 1
    if details["old_filesz"] == details["section_size"] and details["old_memsz"] == details["section_size"]:
        print(f"PT_DYNAMIC already matches SHT_DYNAMIC (0x{details['section_size']:x} bytes)")
    else:
        print("PT_DYNAMIC sizes normalized: "
              f"filesz 0x{details['old_filesz']:x}, memsz 0x{details['old_memsz']:x} "
              f"-> 0x{details['section_size']:x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
