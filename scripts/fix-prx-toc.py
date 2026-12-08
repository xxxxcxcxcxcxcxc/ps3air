#!/usr/bin/env python3
"""Restore the module TOC after direct calls to generated PRX import stubs."""
import re
import struct
import subprocess
import sys
from pathlib import Path

elf = Path(sys.argv[1])
objdump = sys.argv[2]
data = bytearray(elf.read_bytes())
if data[:6] != b'\x7fELF\x02\x02':
    raise SystemExit('expected a big-endian ELF64 file')
program_offset = struct.unpack_from('>Q', data, 32)[0]
program_size, program_count = struct.unpack_from('>HH', data, 54)
segments = []
for i in range(program_count):
    off = program_offset + i * program_size
    kind, flags, file_offset, address, _, file_size, _, _ = struct.unpack_from('>IIQQQQQQ', data, off)
    if kind == 1 and flags & 1:
        segments.append((address, address + file_size, file_offset))

def file_offset(address):
    for begin, end, offset in segments:
        if begin <= address and address + 8 <= end:
            return offset + address - begin
    raise ValueError(f'address {address:x} is outside executable segments')

names = set()
for path in Path('scripts/imports').glob('*.yml'):
    names.update(re.findall(r'^\s*- name:\s*(\w+)', path.read_text(), re.M))
disassembly = subprocess.check_output([objdump, '-d', str(elf)], text=True)
branch = re.compile(r'^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2}\s+){4}bl\s+[0-9a-f]+\s+<__(\w+)>', re.M)
tail_branch = re.compile(r'^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2}\s+){4}b\s+[0-9a-f]+\s+<__(\w+)>', re.M)
for match in tail_branch.finditer(disassembly):
    if match.group(2) in names:
        raise SystemExit(f'unsupported tail call to import at {match.group(1)}')
patched = 0
checked = 0
for match in branch.finditer(disassembly):
    if match.group(2) not in names:
        continue
    checked += 1
    location = file_offset(int(match.group(1), 16)) + 4
    opcode = struct.unpack_from('>I', data, location)[0]
    if opcode == 0x80410028:
        continue
    if opcode != 0x60000000:
        raise SystemExit(f'unexpected instruction after import at {match.group(1)}: {opcode:08x}')
    struct.pack_into('>I', data, location, 0x80410028)  # lwz r2,40(r1)
    patched += 1
if not checked:
    raise SystemExit('no direct import calls were found')
elf.write_bytes(data)
print(f'checked {checked} direct import calls, patched {patched} to restore r2')
