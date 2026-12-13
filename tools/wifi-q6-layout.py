#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Recheck the firmware (amss20.bin, Hexagon) facts behind WifiRddm.h's Q6 receive ring dump. Offline only.

    python3 tools/wifi-q6-layout.py [--fw ../muyu-private-dump/os4040/firmware/kiwi/amss20.bin] [--objdump llvm-objdump]

The ELF's program headers map the code's virtual addresses to file offsets; each function is wrapped in a small ELF so that
llvm-objdump can disassemble it, then every instruction the constants rest on is matched by pattern.
"""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'drivers/soc/wifi/PianoWifi/WifiRddm.h'
FIRMWARE_SHA256 = 'bccb924d0482c1da5b960a7eef4a6e2850c25c211b5464db36acce877256832d'


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def segments(data):
    phoff = struct.unpack_from('<I', data, 28)[0]
    count = struct.unpack_from('<H', data, 44)[0]
    result = []
    for i in range(count):
        kind, off, va, _, filesz, _, _, _ = struct.unpack_from('<8I', data, phoff + 32 * i)
        if kind == 1 and filesz:
            result.append((va, off, filesz))
    return result


def code_at(data, segs, va, length):
    for start, off, size in segs:
        if start <= va and va + length <= start + size:
            return data[off + va - start:off + va - start + length]
    raise ValueError(f'address {va:#x} is not in the image')


def wrap_elf(code, va, path):
    shstr = b'\0.text\0.shstrtab\0'
    text_off = 52
    shstr_off = text_off + len(code)
    shoff = (shstr_off + len(shstr) + 3) & ~3
    header = struct.pack('<16sHHIIIIIHHHHHH', b'\x7fELF\x01\x01\x01' + b'\0' * 9, 1, 164, 1, 0, 0, shoff, 0, 52, 0, 0, 40, 3, 2)

    def section(name, kind, flags, addr, off, size):
        return struct.pack('<IIIIIIIIII', name, kind, flags, addr, off, size, 0, 0, 4, 0)

    table = section(0, 0, 0, 0, 0, 0) + section(1, 1, 6, va, text_off, len(code)) + section(7, 3, 0, 0, shstr_off, len(shstr))
    blob = header + code + shstr
    blob += b'\0' * (shoff - len(blob)) + table
    path.write_bytes(blob)


def disassemble(tool, data, segs, va, length, scratch):
    wrap_elf(code_at(data, segs, va, length), va, scratch)
    text = subprocess.check_output([tool, '-d', '--mcpu=hexagonv73', str(scratch)], text=True)
    return text


def expect(text, address, pattern, what):
    match = re.search(rf'(?m)^\s*{address:x}:\t[0-9a-f ]+\t[0-9a-f]+\s+(?:\{{\s*)?{pattern}', text)
    require(match, f'{what}: expected {pattern} at {address:#x}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--fw', default=str(ROOT.parent / 'muyu-private-dump/os4040/firmware/kiwi/amss20.bin'))
    parser.add_argument('--objdump')
    args = parser.parse_args()
    tool = args.objdump or shutil.which('llvm-objdump') or '/opt/homebrew/opt/llvm/bin/llvm-objdump'
    data = Path(args.fw).read_bytes()
    require(hashlib.sha256(data).hexdigest() == FIRMWARE_SHA256, 'amss20.bin changed, recheck every address')
    segs = segments(data)
    with tempfile.TemporaryDirectory() as tmp:
        verify(tool, data, segs, Path(tmp) / 'slice.elf')
    return 0


def verify(tool, data, segs, scratch):

    ring = disassemble(tool, data, segs, 0x0189be7c, 0xc0, scratch)
    for address, pattern in [
        (0x189be84, r'r24 = memw\(r0\+#0xa4\)'),
        (0x189be8c, r'r6 \+= mpyi\(r1,#0x78\)'),
        (0x189be90, r'r17 = add\(r6,#0x2c8\)'),
        (0x189bea8, r'r19:18 = combine\(#0x1,r1\)'),
        (0x189bee8, r'p0 = cmp\.eq\(r18,#0x1\)'),
        (0x189beec, r'r22 = add\(r17,#0x40\)'),
        (0x189bef0, r'memh\(r17\+#0x34\) = r26'),
        (0x189bef8, r'if \(p0\) r2 = #0x8'),
        (0x189bf00, r'r1:0 = combine\(##0x1851318,r22\)'),
        (0x189bf04, r'memb\(r17\+#0x3a\) = r2'),
        (0x189bf10, r'memh\(r17\+#0x18\) = r27'),
        (0x189bf18, r'memw\(r17\+#0x0\) = r24'),
        (0x189bf2c, r'memw\(r17\+#0x60\) = ##0x1853748'),
        (0x189bf30, r'memw\(r17\+#0x64\) = r17'),
    ]:
        expect(ring, address, pattern, 'wal_rx_ring_setup')

    refill = disassemble(tool, data, segs, 0x01936a94, 0xd0, scratch)
    for address, pattern in [
        (0x1936a98, r'p0 = cmp\.gtu\(r1,#0x4\)'),
        (0x1936ab0, r'r2 = memw\(##0x15423b0\)'),
        (0x1936ab4, r'r2 = memw\(r2\+#0xfc\)'),
        (0x1936ab8, r'r21 = memw\(r2\+#0x4\)'),
        (0x1936ac0, r'r16 \+= mpyi\(r1,#0xc0\)'),
        (0x1936b00, r'r2 = addasl\(r16,r24,#0x4\)'),
        (0x1936b04, r'r3 = add\(r2,#0x58\)'),
        (0x1936b24, r'memw\(r2\+#0x60\) = r3'),
        (0x1936b30, r'r22 = add\(r16,#0x8\)'),
        (0x1936b40, r'memd\(r22\+#0x0\) = r1:0'),
        (0x1936b48, r'memd\(r16\+#0x10\) = r1:0'),
        (0x1936b50, r'memd\(r16\+#0x18\) = r1:0'),
        (0x1936b58, r'r2 = add\(#0x2,asl\(r2,#0x1\)\)'),
        (0x1936b5c, r'memw\(r16\+#0x20\) = r2.new'),
    ]:
        expect(refill, address, pattern, 'wal_rx_refill_ring_setup')

    # This callback walks indices 4..6. Its proximity to the saved context
    # does not put it on the faulting stack. The target is outside this ELF.
    callback = disassemble(tool, data, segs, 0x18510dc, 0x244, scratch)
    for address, pattern in [
        (0x1851100, r'r2 = add\(r19,#0xaf8\)'),
        (0x1851128, r'r17 = #0x4'),
        (0x185112c, r'r20 = add\(r19,#0x510\)'),
        (0x18511cc, r'r3 = memw\(r19\+#0xaf4\)'),
        (0x1851210, r'r20 = add\(r20,#0x78\)'),
        (0x1851218, r'if \(!cmp.eq\(r17.new,#0x7\)\) jump:t 0x1851158'),
        (0x185131c, r'r0 = r1\s*; jump 0x1c01d2c'),
    ]:
        expect(callback, address, pattern, 'RX callbacks')
    for target in (0x1c01d2c, 0x1c01bfc, 0x1cbbedc):
        require(not any(base <= target < base + size for base, _, size in segs),
                f'{target:#x} is now file-backed; review the missing code assumption')
    print('Q6 callbacks: idx1 special byte +0x3a=8, +0x40 callback 0x1851318 jumps to 0x1c01d2c; '
          'target and assert addresses outside file-backed AMSS segments')

    header = HEADER.read_text()
    for pattern in [r'kQ6SramBase\s*=\s*0x01400000u', r'kQ6RxRingCb\s*=\s*0x01853748u', r'kQ6RxRingCbAt\s*=\s*0x60\b',
                    r'kQ6RxRingSelfAt\s*=\s*0x64\b', r'kQ6RxRingBytes\s*=\s*0x78\b', r'kQ6RxRingArrayAt\s*=\s*0x2c8\b',
                    r'kQ6RefillRoot\s*=\s*0x015423b0u', r'kQ6RefillStride\s*=\s*0xc0\b']:
        require(re.search(pattern, header), f'WifiRddm.h: missing {pattern}')
    print('Q6 layout: wal_rx_ring_setup ring = rx_ctxt + 0x2c8 + 0x78*i, [+0x60] = 0x01853748, [+0x64] = self; '
          'refill entry = [[[0x015423b0]+0xfc]+4] + 0xc0*id; WifiRddm.h constants match')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, subprocess.CalledProcessError) as error:
        print('FAIL:', error, file=sys.stderr)
        sys.exit(1)
