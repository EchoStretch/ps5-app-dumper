"""Rebuilds the ELF printed by gpufile.c and checks it. Usage: gpufile_check.py LOG OUT"""
import hashlib, re, struct, sys

def parse(text, tag):
    out = bytearray()
    for at, data in re.findall(r'^%s ([0-9a-f]{6}) ([0-9a-f]+)\s*$' % tag, text, re.M):
        if int(at, 16) != len(out): raise SystemExit('%s: gap at %s' % (tag, at))
        out += bytes.fromhex(data)
    return bytes(out)

text = open(sys.argv[1], errors='replace').read().replace('\r', '')
elf, info = parse(text, 'FILE'), parse(text, 'INFO')
want = int(re.search(r'END (\d+) bytes sent', text)[1])
assert len(elf) == want and len(info) == 0x40 and elf[:4] == b'\x7fELF', (len(elf), want, len(info))
# The digest covers the file up to the end of the last stored segment. A note
# after that is in the program headers but not in the SELF, so it is left out.
STORED = (1, 0x61000000, 0x61000010, 0x6FFFFF00, 0x6FFFFF01)
phoff, phnum = struct.unpack_from('<Q', elf, 0x20)[0], struct.unpack_from('<H', elf, 0x38)[0]
ph = [struct.unpack_from('<IIQQQQQQ', elf, phoff + 56 * i) for i in range(phnum)]
end = max(p[2] + p[5] for p in ph if p[0] in STORED)
if any(elf[end:]): raise SystemExit('unexpected data after the last stored segment')
elf = elf[:end]
open(sys.argv[2], 'wb').write(elf)
print('%d bytes, program id %016x' % (len(elf), struct.unpack_from('<Q', info)[0]))
print('sha256   ', hashlib.sha256(elf).hexdigest())
print('in header', info[0x20:].hex(), 'MATCH' if hashlib.sha256(elf).digest() == info[0x20:] else 'differs')
