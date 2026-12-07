#!/usr/bin/env python3
"""Synthetic ELF64 fixtures for the post-link PT_DYNAMIC normalizer."""
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from normalize_dynamic_segment import ElfNormalizationError, normalize_elf

ELF_HEADER = struct.Struct("<16sHHIQQQIHHHHHH")
PROGRAM_HEADER = struct.Struct("<IIQQQQQQ")
SECTION_HEADER = struct.Struct("<IIQQQQIIQQ")
DYNAMIC_ENTRY = struct.Struct("<qQ")
PT_DYNAMIC = 2
SHT_DYNAMIC = 6
PHOFF = ELF_HEADER.size
DYN_OFFSET = 0x200
SHOFF = 0x300
DYN_ADDR = 0x4000


def make_elf(*, ph_type=PT_DYNAMIC, duplicate_ph=False, section_count=1,
             section_offset=DYN_OFFSET, section_addr=DYN_ADDR,
             section_size=32, ph_filesz=0x80, ph_memsz=0x90,
             tags=(1, 0), elf_class=2, elf_data=1):
    phdrs = [PROGRAM_HEADER.pack(
        ph_type, 4, DYN_OFFSET, DYN_ADDR, DYN_ADDR, ph_filesz, ph_memsz, 16
    )]
    if duplicate_ph:
        phdrs.append(phdrs[0])
    section_headers = [SECTION_HEADER.pack(0, 0, 0, 0, 0, 0, 0, 0, 0, 0)]
    for _ in range(section_count):
        section_headers.append(SECTION_HEADER.pack(
            0, SHT_DYNAMIC, 2, section_addr, section_offset, section_size,
            0, 0, 8, DYNAMIC_ENTRY.size
        ))
    phnum = len(phdrs)
    shnum = len(section_headers)
    file_size = max(SHOFF + shnum * SECTION_HEADER.size,
                    DYN_OFFSET + max(section_size, len(tags) * DYNAMIC_ENTRY.size),
                    PHOFF + phnum * PROGRAM_HEADER.size)
    data = bytearray(file_size)
    ident = b"\x7fELF" + bytes((elf_class, elf_data, 1)) + b"\0" * 9
    ELF_HEADER.pack_into(
        data, 0, ident, 3, 62, 1, 0, PHOFF, SHOFF, 0,
        ELF_HEADER.size, PROGRAM_HEADER.size, phnum,
        SECTION_HEADER.size, shnum, 0
    )
    for i, phdr in enumerate(phdrs):
        start = PHOFF + i * PROGRAM_HEADER.size
        data[start:start + PROGRAM_HEADER.size] = phdr
    for i, shdr in enumerate(section_headers):
        start = SHOFF + i * SECTION_HEADER.size
        data[start:start + SECTION_HEADER.size] = shdr
    for i, tag in enumerate(tags):
        DYNAMIC_ENTRY.pack_into(data, DYN_OFFSET + i * DYNAMIC_ENTRY.size, tag, 0)
    return bytes(data)


class DynamicNormalizerTests(unittest.TestCase):
    def test_normalizes_sizes_and_changes_only_the_two_program_header_fields(self):
        original = make_elf()
        normalized, details = normalize_elf(original)
        ph = PROGRAM_HEADER.unpack_from(normalized, PHOFF)
        self.assertEqual(ph[5], 32)
        self.assertEqual(ph[6], 32)
        allowed = set(range(PHOFF + 32, PHOFF + 48))
        changed = {i for i, (before, after) in enumerate(zip(original, normalized))
                   if before != after}
        self.assertTrue(changed)
        self.assertLessEqual(changed, allowed)
        self.assertEqual(details["section_size"], 32)
        self.assertEqual(details["old_filesz"], 0x80)
        self.assertEqual(details["old_memsz"], 0x90)

    def test_leaves_already_normalized_elf_unchanged(self):
        original = make_elf(ph_filesz=32, ph_memsz=32)
        normalized, _ = normalize_elf(original)
        self.assertEqual(normalized, original)

    def test_rejects_malformed_or_ambiguous_inputs_without_mutating_them(self):
        invalid = [
            make_elf(ph_type=1),
            make_elf(duplicate_ph=True),
            make_elf(section_count=0),
            make_elf(section_count=2),
            make_elf(section_offset=DYN_OFFSET + 8),
            make_elf(section_addr=DYN_ADDR + 8),
            make_elf(ph_filesz=16),
            make_elf(ph_memsz=16),
            make_elf(tags=(1, 1)),
            make_elf(elf_class=1),
            make_elf(elf_data=2),
        ]
        for original in invalid:
            with self.subTest(size=len(original)):
                before = bytes(original)
                with self.assertRaises(ElfNormalizationError):
                    normalize_elf(original)
                self.assertEqual(original, before)

    def test_rejects_dynamic_entries_overlapping_program_headers(self):
        data = bytearray(make_elf(section_offset=PHOFF + 32))
        # The two size fields masquerade as the first dynamic entry and the
        # zero p_align field as DT_NULL. Repairing the sizes would edit both.
        struct.pack_into("<Q", data, PHOFF + 8, PHOFF + 32)
        struct.pack_into("<Q", data, PHOFF + 48, 0)
        with self.assertRaisesRegex(ElfNormalizationError, "overlap"):
            normalize_elf(data)

    def test_accepts_multiple_terminal_null_entries(self):
        original = make_elf(section_size=64, ph_filesz=64, ph_memsz=64,
                            tags=(1, 0, 0, 0))
        normalized, _ = normalize_elf(original)
        self.assertEqual(normalized, original)

    def test_rejects_nonnull_entries_after_terminator(self):
        with self.assertRaisesRegex(ElfNormalizationError, "DT_NULL"):
            normalize_elf(make_elf(section_size=64, tags=(1, 0, 2, 0)))

    def test_post_link_cli_normalizes_fixture_and_fails_closed(self):
        cli = ROOT / "tools" / "normalize_dynamic_segment.py"
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "fixture.elf"
            original = make_elf()
            path.write_bytes(original)
            command = [sys.executable, str(cli), str(path)]

            first = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(first.returncode, 0, first.stderr)
            normalized = path.read_bytes()
            ph = PROGRAM_HEADER.unpack_from(normalized, PHOFF)
            self.assertEqual((ph[5], ph[6]), (32, 32))
            self.assertIn("PT_DYNAMIC sizes normalized", first.stdout)

            second = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(second.returncode, 0, second.stderr)
            self.assertEqual(path.read_bytes(), normalized)
            self.assertIn("already matches", second.stdout)

            bad = Path(directory) / "bad.elf"
            bad_bytes = make_elf(section_count=2)
            bad.write_bytes(bad_bytes)
            rejected = subprocess.run(
                [sys.executable, str(cli), str(bad)], capture_output=True, text=True
            )
            self.assertNotEqual(rejected.returncode, 0)
            self.assertEqual(bad.read_bytes(), bad_bytes)


if __name__ == "__main__":
    unittest.main(verbosity=2)
