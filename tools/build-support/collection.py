#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link Xiaomi Pad 7 Pro (muyu) Phase 1A MVP native kexts into the 27.3 kernel collection."""
import argparse
import json
import os
from pathlib import Path
import plistlib
import runpy
import struct
import subprocess
import sys
import tempfile
import tomllib

PAGE_PROFILES = ('4k', 'mixed16k')
WORK = Path.cwd()
INPUTS = Path('/build/driver-inputs')
OBJECTS = Path('/build/native-kexts')
KEEP = Path('/project/kernel/config/desktop-kc-keep.txt')
KC_PAGE_SIZE = 0x4000
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2
LC_FUNCTION_STARTS = 0x26
CHAINED_PTR_TARGET_MASK = 0x3fffffff
CHAINED_PTR_WINDOW = 1 << 30


def profile_paths(page_profile='4k'):
    if page_profile == '4k':
        suffix = ''
    elif page_profile == 'mixed16k':
        suffix = '-16k'
    else:
        raise ValueError(f'Unknown page profile: {page_profile!r}')
    return {
        'suffix': suffix,
        'objects': Path(f'/build/native-kexts{suffix}'),
        'persistent_objects': Path(f'/build/persistent-kexts{suffix}'),
        'kernel': WORK / f'out/k27{suffix}/kernel.macho',
    }
MODULES = ('ARMPlatformStandIn', 'NativeUfs', 'NativeRamBlock', 'PianoDpu',
           'NativeGopDisplay', 'PianoNullEthernet', 'SoftwareAES', 'MuyuTouch', 'PianoInput',
           'MuyuBacklight', 'MuyuKeyboard', 'MuyuSensors', 'Sm8750Policy', 'MuyuDevProxy', 'MuyuThermal', 'MuyuGpu', 'PianoVideo',
           'MuyuAdspCore', 'MuyuPower', 'PianoDwc3', 'PianoUsbHost', 'MuyuAudioBackend', 'MuyuAudioOutput', 'PianoUsbHostStackA2', 'PianoXhciHost', 'PianoWifi', 'PianoWifiEthernet',
           'Sm8750Bluetooth')

SANDBOX = 'com.apple.security.sandbox'
SANDBOX_SYSCTLBYNAME = '_k27_sandbox_sysctlbyname'
AMFI = 'com.apple.driver.AppleMobileFileIntegrity'
AMFI_PAGE_SHIFT = '_k27_amfi_page_shift'


def _defined_kernel_symbols(kc, names):
    old = kc.macho('com.apple.kernel')
    return {value for name, kind, sect, desc, value in kc.symbols(old)
            if name in names and (kind & 0x0e) == 0x0e and not (kind & 0xe0)}


def _bundle_ranges(kc, bundle):
    return [(s['va'], s['va'] + s['size']) for s in kc.macho(bundle)['segments']
            if s['size'] and s['name'] != '__LINKEDIT']


def _in_ranges(va, ranges):
    return any(low <= va < high for low, high in ranges)


def sandbox_sysctlbyname_slot(kc):
    """Locate com.apple.security.sandbox's sole chained pointer to _sysctlbyname."""
    targets = _defined_kernel_symbols(kc, {'_sysctlbyname', '_kernel_sysctlbyname'})
    if not targets:
        raise ValueError('com.apple.kernel does not define _sysctlbyname')
    sandbox = _bundle_ranges(kc, SANDBOX)
    sites = [site for site, value, target, *_ in kc.chained_sites()
             if target in targets and _in_ranges(site, sandbox)]
    if len(sites) != 1:
        raise ValueError(f'{SANDBOX} has {len(sites)} pointers to _sysctlbyname, expected one')
    print(f'Sandbox _sysctlbyname slot {sites[0]:#x} -> {SANDBOX_SYSCTLBYNAME}')
    return sites[0]


def amfi_page_shift_slot(kc):
    """Locate AMFI's sole chained pointer to _PAGE_SHIFT_CONST."""
    targets = _defined_kernel_symbols(kc, {'_PAGE_SHIFT_CONST'})
    if not targets:
        raise ValueError('com.apple.kernel does not define _PAGE_SHIFT_CONST')
    amfi = _bundle_ranges(kc, AMFI)
    sites = [site for site, value, target, *_ in kc.chained_sites()
             if target in targets and _in_ranges(site, amfi)]
    if len(sites) != 1:
        raise ValueError(f'{AMFI} has {len(sites)} pointers to _PAGE_SHIFT_CONST, expected one')
    print(f'AMFI _PAGE_SHIFT_CONST slot {sites[0]:#x} -> {AMFI_PAGE_SHIFT}')
    return sites[0]


def _protected_slots(kc):
    """Collect invariant chained-pointer slots (Sandbox, AMFI) present in kc."""
    slots = {}
    all_sites = None
    specs = (
        ('sandbox_sysctlbyname_slot', SANDBOX,
         {'_sysctlbyname', '_kernel_sysctlbyname', SANDBOX_SYSCTLBYNAME}),
        ('amfi_page_shift_slot', AMFI,
         {'_PAGE_SHIFT_CONST', AMFI_PAGE_SHIFT}),
    )
    for label, bundle, sym_names in specs:
        if bundle not in kc.entries or 'com.apple.kernel' not in kc.entries:
            continue
        targets = _defined_kernel_symbols(kc, sym_names)
        if not targets:
            continue
        if all_sites is None:
            all_sites = list(kc.chained_sites())
        ranges = _bundle_ranges(kc, bundle)
        sites = [(site, value) for site, value, target, *_ in all_sites
                 if target in targets and _in_ranges(site, ranges)]
        if len(sites) != 1:
            raise ValueError(f'{label}: {bundle} has {len(sites)} matching pointers, expected one')
        site, value = sites[0]
        slots[label] = (site, value)
    return slots


def _sext(value, bits):
    return value - (1 << bits) if value >> (bits - 1) else value


def _adrp_decode(word, pc):
    if (word & 0x9f000000) != 0x90000000:
        return None
    imm = _sext((((word >> 5) & 0x7ffff) << 2) | ((word >> 29) & 3), 21)
    return (pc & ~0xfff) + (imm << 12)


def _adrp_encode(word, new_pc, target_page):
    diff = target_page - (new_pc & ~0xfff)
    if diff & 0xfff:
        raise ValueError(f'ADRP target {target_page:#x} is not 4 KiB aligned')
    imm_pages = diff >> 12
    if not -(1 << 20) <= imm_pages < (1 << 20):
        raise ValueError(
            f'ADRP at {new_pc:#x} cannot reach target page {target_page:#x} '
            f'(delta {imm_pages:#x} pages exceeds signed 21-bit range)')
    immlo = imm_pages & 0x3
    immhi = (imm_pages >> 2) & 0x7ffff
    return (word & 0x9f00001f) | (immlo << 29) | (immhi << 5)


def _adrp_exact_consumer_addr(image, start_off, idx, size, rd, target_page):
    """If the instruction after ADRP resolves a concrete byte offset off rd, return it."""
    if idx + 4 >= size:
        return None
    next_w, = struct.unpack_from('<I', image, start_off + idx + 4)
    # 64-bit ADD (immediate, shift=0): 1001 0001 00 imm12 Rn Rd
    if (next_w & 0xffc00000) == 0x91000000 and ((next_w >> 5) & 0x1f) == rd:
        return target_page + ((next_w >> 10) & 0xfff)
    # Unsigned-offset LDR/STR (GPR or SIMD/FP): xx11 1x01 xx imm12 Rn Rt
    if (next_w & 0x3b000000) == 0x39000000 and ((next_w >> 5) & 0x1f) == rd:
        sz = (next_w >> 30) & 3
        is_vec = (next_w >> 26) & 1
        opc = (next_w >> 22) & 3
        scale = 4 if (is_vec and sz == 0 and (opc & 2) == 2) else sz
        return target_page + (((next_w >> 10) & 0xfff) << scale)
    return None


def _rewrite_adrp(image, start_off, size, old_va, new_va, moved_ranges=(), segment_deltas=None):
    """Rewrite ADRP instructions in relocated __TEXT_EXEC bytes.

    Fails closed if an ADRP targets a 4 KiB page shared by segments with conflicting
    relocation deltas and cannot be uniquely disambiguated by the following instruction.
    """
    if size % 4:
        raise ValueError(f'__TEXT_EXEC size {size:#x} is not 4-byte aligned')
    delta = new_va - old_va
    old_end = old_va + size
    if segment_deltas is None:
        all_segs = list(moved_ranges)
        if not any(lo == old_va and hi == old_end for lo, hi, _ in all_segs):
            all_segs.append((old_va, old_end, delta))
    else:
        all_segs = list(segment_deltas)
    rewritten = 0
    for idx in range(0, size, 4):
        word, = struct.unpack_from('<I', image, start_off + idx)
        old_pc = old_va + idx
        target_page = _adrp_decode(word, old_pc)
        if target_page is None:
            continue
        page_end = target_page + 0x1000
        page_deltas = {
            seg_delta for seg_lo, seg_hi, seg_delta in all_segs
            if seg_lo < page_end and target_page < seg_hi
        }
        if not page_deltas:
            target_delta = 0
        elif len(page_deltas) == 1:
            target_delta = next(iter(page_deltas))
        else:
            rd = word & 0x1f
            exact_addr = _adrp_exact_consumer_addr(image, start_off, idx, size, rd, target_page)
            exact_deltas = (
                {
                    seg_delta for seg_lo, seg_hi, seg_delta in all_segs
                    if seg_lo <= exact_addr < seg_hi
                }
                if exact_addr is not None else set()
            )
            if len(exact_deltas) != 1:
                raise ValueError(
                    f'evict: ambiguous ADRP at {old_pc:#x} targets shared 4 KiB boundary page '
                    f'{target_page:#x} with conflicting deltas {sorted(hex(d) for d in page_deltas)}')
            target_delta = next(iter(exact_deltas))
        if target_delta == delta:
            # Both PC and target move identically under page-offset-preserving relocation.
            continue
        new_pc = old_pc + delta
        dest_page = target_page + target_delta
        new_word = _adrp_encode(word, new_pc, dest_page)
        struct.pack_into('<I', image, start_off + idx, new_word)
        rewritten += 1
    return rewritten


def _decode_uleb128_stream(blob):
    values = []
    idx = 0
    while idx < len(blob):
        result = 0
        shift = 0
        while True:
            if idx >= len(blob):
                raise ValueError('truncated ULEB128 in LC_FUNCTION_STARTS')
            byte = blob[idx]
            idx += 1
            result |= (byte & 0x7f) << shift
            if not (byte & 0x80):
                break
            shift += 7
        if result == 0:
            break
        values.append(result)
    return values


def _encode_uleb128_stream(values):
    out = bytearray()
    for val in values:
        if val <= 0:
            raise ValueError(f'non-positive LC_FUNCTION_STARTS delta {val:#x}')
        while True:
            byte = val & 0x7f
            val >>= 7
            if val:
                out.append(byte | 0x80)
            else:
                out.append(byte)
                break
    out.append(0)
    return bytes(out)


def _update_segment_headers(image, macho, old_va, new_va, size, kc):
    """Update __TEXT_EXEC LC_SEGMENT_64 and its section headers for a relocated segment."""
    delta = new_va - old_va
    new_off = kc.file_offset(new_va, size)
    file_delta = new_off - kc.file_offset(old_va, size)
    header_at = macho['header_at']
    ncmds, = struct.unpack_from('<I', image, header_at + 16)
    off = header_at + 32
    updated = False
    for _ in range(ncmds):
        cmd, clen = struct.unpack_from('<II', image, off)
        if cmd == LC_SEGMENT_64:
            name = image[off + 8:off + 24].split(b'\0')[0].decode()
            if name == '__TEXT_EXEC':
                struct.pack_into('<Q', image, off + 24, new_va)
                struct.pack_into('<Q', image, off + 40, new_off)
                nsects, = struct.unpack_from('<I', image, off + 64)
                for sidx in range(nsects):
                    sat = off + 72 + sidx * 80
                    saddr, = struct.unpack_from('<Q', image, sat + 32)
                    soff, = struct.unpack_from('<I', image, sat + 48)
                    struct.pack_into('<Q', image, sat + 32, saddr + delta)
                    if soff:
                        new_soff = soff + file_delta
                        if new_soff < 0 or new_soff > 0xffffffff:
                            raise ValueError(
                                f'{macho["name"]}: section fileoff {new_soff:#x} out of uint32 range')
                        struct.pack_into('<I', image, sat + 48, new_soff)
                updated = True
                break
        off += clen
    if not updated:
        raise ValueError(f'{macho["name"]}: missing __TEXT_EXEC LC_SEGMENT_64')


def _update_symtab(image, macho, old_va, old_end, delta):
    """Shift defined symbols in [old_va, old_end) inside macho's LC_SYMTAB."""
    if macho['symtab'] is None:
        return 0
    symoff, nsyms, _stroff, _strsize = macho['symtab']
    updated = 0
    for idx in range(nsyms):
        at = symoff + idx * 16
        _strx, kind, _sect, _desc, value = struct.unpack_from('<IBBHQ', image, at)
        if (kind & 0x0e) == 0x0e and not (kind & 0xe0) and old_va <= value < old_end:
            struct.pack_into('<Q', image, at + 8, value + delta)
            updated += 1
    return updated


def _update_function_starts(image, macho, old_va, old_end, delta):
    """Shift LC_FUNCTION_STARTS entries in [old_va, old_end) by delta."""
    header_at = macho['header_at']
    header_va = macho['header_va']
    ncmds, = struct.unpack_from('<I', image, header_at + 16)
    off = header_at + 32
    fs_cmd = None
    for _ in range(ncmds):
        cmd, clen = struct.unpack_from('<II', image, off)
        if cmd == LC_FUNCTION_STARTS:
            fs_cmd = struct.unpack_from('<II', image, off + 8)
            break
        off += clen
    if fs_cmd is None:
        return 0
    dataoff, datasize = fs_cmd
    if datasize == 0:
        return 0
    deltas = _decode_uleb128_stream(bytes(image[dataoff:dataoff + datasize]))
    if not deltas:
        return 0
    addrs = []
    cur = header_va
    for d in deltas:
        cur += d
        addrs.append(cur)
    moved = 0
    new_addrs = []
    for addr in addrs:
        if old_va <= addr < old_end:
            new_addrs.append(addr + delta)
            moved += 1
        else:
            new_addrs.append(addr)
    if moved == 0:
        return 0
    new_addrs.sort()
    new_deltas = []
    prev = header_va
    for addr in new_addrs:
        if addr <= prev:
            raise ValueError(
                f'{macho["name"]}: relocated function start {addr:#x} is not strictly above {prev:#x}')
        new_deltas.append(addr - prev)
        prev = addr
    encoded = _encode_uleb128_stream(new_deltas)
    if len(encoded) > datasize:
        raise ValueError(
            f'{macho["name"]}: relocated LC_FUNCTION_STARTS ({len(encoded)} bytes) '
            f'exceeds allocated slot ({datasize} bytes)')
    image[dataoff:dataoff + datasize] = encoded + bytes(datasize - len(encoded))
    return moved


def _choose_exec_holes(evictions, region_lo, region_hi, occupied, page_size=KC_PAGE_SIZE):
    """Best-fit placement for evicted __TEXT_EXEC segments preserving page offset."""
    placements = {}
    used = sorted(occupied)
    for bundle, old_va, size in sorted(evictions, key=lambda item: (-item[2], item[1], item[0])):
        page_off = old_va % page_size
        gaps = []
        cursor = region_lo
        for lo, hi in used:
            if hi <= cursor:
                continue
            if lo >= region_hi:
                break
            if lo > cursor:
                gaps.append((cursor, min(lo, region_hi)))
            cursor = max(cursor, hi)
        if cursor < region_hi:
            gaps.append((cursor, region_hi))
        best = None
        largest = 0
        for gap_lo, gap_hi in gaps:
            largest = max(largest, gap_hi - gap_lo)
            aligned = gap_lo + ((page_off - gap_lo) % page_size)
            if aligned + size <= gap_hi:
                candidate = (gap_hi - gap_lo, aligned, gap_lo, gap_hi)
                if best is None or candidate < best:
                    best = candidate
        if best is None:
            raise ValueError(
                f'evict: no same-page-offset hole for {bundle} '
                f'(size={size:#x}, page_offset={page_off:#x}, largest_gap={largest:#x})')
        _, new_va, _, _ = best
        placements[bundle] = new_va
        used.append((new_va, new_va + size))
        used.sort()
    return placements


def _dependency_closure(info, roots, exclude=()):
    by_id = {entry['CFBundleIdentifier']: entry for entry in info}
    keep, todo = set(), list(roots)
    while todo:
        name = todo.pop()
        if name in keep or name not in by_id or name in exclude:
            continue
        keep.add(name)
        todo.extend(by_id[name].get('OSBundleLibraries', {}))
    return keep


def _kernel_exec_range_for_kc(kernel_path, kc_base):
    """Return custom kernel __TEXT_EXEC (lo, hi) mapped into kc_base address space."""
    data = Path(kernel_path).read_bytes()
    ncmds, = struct.unpack_from('<I', data, 16)
    off = 32
    text_va = None
    exec_seg = None
    for _ in range(ncmds):
        cmd, clen = struct.unpack_from('<II', data, off)
        if cmd == LC_SEGMENT_64:
            name = data[off + 8:off + 24].split(b'\0')[0].decode()
            va, size = struct.unpack_from('<QQ', data, off + 24)
            if name == '__TEXT':
                text_va = va
            elif name == '__TEXT_EXEC':
                exec_seg = (va, size)
        off += clen
    if text_va is None or exec_seg is None:
        raise ValueError(f'{kernel_path}: missing __TEXT or __TEXT_EXEC segment')
    kernel_base = text_va - KC_PAGE_SIZE
    exec_lo = kc_base + (exec_seg[0] - kernel_base)
    return (exec_lo, exec_lo + exec_seg[1])


def evict(path, kernel_exec_range, keep_bundles, *, fileset_kc=None, out_path=None,
          reserved_bundles=()):
    """Relocate kept kext __TEXT_EXEC segments overlapping kernel_exec_range into pruned gaps.

    `reserved_bundles` names bundles that are not kept (such as `com.apple.kernel` and
    `stands_in_for` targets) whose original segment VA ranges kc-build.py still inspects
    during relocation and stand-in rebinding, so no evicted segment may land in them.

    When no kept kext overlaps kernel_exec_range, returns [] without modifying path
    (if out_path is supplied and differs from path, copies path verbatim).
    """
    path = Path(path)
    if fileset_kc is None:
        sys.path.insert(0, str(WORK / 'scripts'))
        import fileset_kc as _fileset_kc
        fileset_kc = _fileset_kc
    raw = path.read_bytes()
    kc = fileset_kc.Kernelcache(raw)
    keep = {b for b in keep_bundles if b in kc.entries and b != 'com.apple.kernel'}
    k_lo, k_hi = kernel_exec_range
    if k_hi <= k_lo:
        raise ValueError(f'evict: invalid kernel __TEXT_EXEC range {k_lo:#x}-{k_hi:#x}')

    evictions = []
    evict_info = {}
    for bundle in sorted(keep):
        macho = kc.macho(bundle)
        exec_seg = next((s for s in macho['segments'] if s['name'] == '__TEXT_EXEC' and s['size']), None)
        if exec_seg is None:
            continue
        va, size = exec_seg['va'], exec_seg['size']
        if va < k_hi and k_lo < va + size:
            evictions.append((bundle, va, size))
            evict_info[bundle] = (macho, exec_seg)

    if not evictions:
        if out_path is not None and Path(out_path) != path:
            Path(out_path).write_bytes(raw)
        return []

    protected = _protected_slots(kc)
    top_exec = next((s for s in kc.segments if s['name'] == '__TEXT_EXEC'), None)
    if top_exec is None:
        raise ValueError('evict: collection has no top-level __TEXT_EXEC segment')
    region_lo = top_exec['va']
    region_hi = top_exec['va'] + top_exec['size']

    # Reserve custom kernel __TEXT_EXEC, every non-evicted segment of kept kexts,
    # every original segment of reserved bundles (old kernel / stand-in targets that
    # kc-build.py inspects by VA), and the exact page of every protected pointer slot.
    occupied = [(k_lo, k_hi)]
    reserved_ranges = []
    evict_set = {b for b, _, _ in evictions}
    for bundle in keep:
        for seg in kc.macho(bundle)['segments']:
            if not seg['size'] or seg['name'] == '__LINKEDIT':
                continue
            if bundle in evict_set and seg['name'] == '__TEXT_EXEC':
                continue
            occupied.append((seg['va'], seg['va'] + seg['size']))
    for bundle in sorted(set(reserved_bundles)):
        if bundle not in kc.entries:
            continue
        for seg in kc.macho(bundle)['segments']:
            if not seg['size'] or seg['name'] == '__LINKEDIT':
                continue
            r_lo, r_hi = seg['va'], seg['va'] + seg['size']
            occupied.append((r_lo, r_hi))
            reserved_ranges.append((r_lo, r_hi, bundle, seg['name']))
    for label, (slot_va, _) in protected.items():
        slot_page = slot_va & ~(KC_PAGE_SIZE - 1)
        occupied.append((slot_page, slot_page + KC_PAGE_SIZE))

    placements = _choose_exec_holes(evictions, region_lo, region_hi, occupied, KC_PAGE_SIZE)

    # Fail closed if any placement overlaps a protected slot, reserved bundle, or kernel __TEXT_EXEC.
    moves = []
    moved_ranges = []
    for bundle, old_va, size in evictions:
        new_va = placements[bundle]
        if new_va % KC_PAGE_SIZE != old_va % KC_PAGE_SIZE:
            raise ValueError(
                f'evict: {bundle} placement {new_va:#x} lost page offset of {old_va:#x}')
        if new_va < k_hi and k_lo < new_va + size:
            raise ValueError(
                f'evict: {bundle} placement {new_va:#x}-{new_va + size:#x} '
                f'overlaps kernel __TEXT_EXEC {k_lo:#x}-{k_hi:#x}')
        for r_lo, r_hi, r_bundle, r_seg in reserved_ranges:
            if new_va < r_hi and r_lo < new_va + size:
                raise ValueError(
                    f'evict: {bundle} placement {new_va:#x}-{new_va + size:#x} '
                    f'overlaps reserved bundle {r_bundle} {r_seg} {r_lo:#x}-{r_hi:#x}')
        for label, (slot_va, _) in protected.items():
            if new_va <= slot_va < new_va + size:
                raise ValueError(
                    f'evict: {bundle} placement {new_va:#x}-{new_va + size:#x} '
                    f'would clobber {label} at {slot_va:#x}')
        delta = new_va - old_va
        moves.append((bundle, old_va, new_va, size))
        moved_ranges.append((old_va, old_va + size, delta))

    # Track all kept segment deltas so _rewrite_adrp detects shared 4 KiB boundary pages.
    segment_deltas = list(moved_ranges)
    for bundle in keep:
        for seg in kc.macho(bundle)['segments']:
            if not seg['size'] or seg['name'] == '__LINKEDIT':
                continue
            if bundle in evict_set and seg['name'] == '__TEXT_EXEC':
                continue
            segment_deltas.append((seg['va'], seg['va'] + seg['size'], 0))

    image = bytearray(raw)
    # Stage source code buffers before zeroing old regions to handle overlapping moves safely.
    staged = {}
    for bundle, old_va, new_va, size in moves:
        old_off = kc.file_offset(old_va, size)
        staged[bundle] = bytes(image[old_off:old_off + size])
    for bundle, old_va, new_va, size in moves:
        old_off = kc.file_offset(old_va, size)
        image[old_off:old_off + size] = bytes(size)
    for bundle, old_va, new_va, size in moves:
        new_off = kc.file_offset(new_va, size)
        image[new_off:new_off + size] = staged[bundle]
        _rewrite_adrp(image, new_off, size, old_va, new_va, moved_ranges, segment_deltas)

    # Rewrite chained pointers targeting any moved __TEXT_EXEC range.
    protected_vas = {slot_va: label for label, (slot_va, _) in protected.items()}
    base = kc.base
    for site_va, value, target_va, *_ in kc.chained_sites():
        if any(old_va <= site_va < old_end for old_va, old_end, _ in moved_ranges):
            raise ValueError(
                f'evict: chained pointer site {site_va:#x} lies inside moved __TEXT_EXEC')
        for old_va, old_end, delta in moved_ranges:
            if old_va <= target_va < old_end:
                if site_va in protected_vas:
                    raise ValueError(
                        f'evict: relocating target {target_va:#x} would modify '
                        f'{protected_vas[site_va]} at {site_va:#x}')
                new_target = target_va + delta
                rel = new_target - base
                if not 0 <= rel < CHAINED_PTR_WINDOW:
                    raise ValueError(
                        f'evict: chained pointer at {site_va:#x} targets {new_target:#x} '
                        f'outside 1 GiB collection window')
                site_off = kc.file_offset(site_va, 8)
                new_value = (value & ~CHAINED_PTR_TARGET_MASK) | rel
                struct.pack_into('<Q', image, site_off, new_value)
                break

    # Update Mach-O headers, symtab, and LC_FUNCTION_STARTS for every relocated kext.
    for bundle, old_va, new_va, size in moves:
        macho, _ = evict_info[bundle]
        delta = new_va - old_va
        _update_segment_headers(image, macho, old_va, new_va, size, kc)
        _update_symtab(image, macho, old_va, old_va + size, delta)
        _update_function_starts(image, macho, old_va, old_va + size, delta)

    # Final invariant verification for Sandbox and AMFI protected slots.
    for label, (slot_va, orig_value) in protected.items():
        slot_off = kc.file_offset(slot_va, 8)
        cur_value, = struct.unpack_from('<Q', image, slot_off)
        if cur_value != orig_value:
            raise ValueError(
                f'evict: invariant violated: {label} at {slot_va:#x} changed '
                f'from {orig_value:#x} to {cur_value:#x}')

    target_path = Path(out_path) if out_path is not None else path
    target_path.write_bytes(image)
    for bundle, old_va, new_va, size in moves:
        print(f'evict: {bundle} __TEXT_EXEC {old_va:#x} -> {new_va:#x} ({size:#x} bytes)')
    return moves


def extra_rebinds(path, fileset_kc):
    kc = fileset_kc.Kernelcache(Path(path).read_bytes())
    return [(sandbox_sysctlbyname_slot(kc), SANDBOX_SYSCTLBYNAME)]


def readback(path, expected, codeless):
    sys.path.insert(0, str(WORK / 'scripts'))
    from fileset_kc import Kernelcache
    collection = Kernelcache(path.read_bytes())
    info = next(s for s in collection.segments if s['name'] == '__PRELINK_INFO')['sections'][0]
    start = info['fileoff']
    plist = plistlib.loads(collection.data[start:start + info['size']].rstrip(b'\0'))
    bundles = plist['_PrelinkInfoDictionary']
    names = {b['CFBundleIdentifier'] for b in bundles}
    for b in bundles:
        missing = set(b.get('OSBundleLibraries', {})) - names
        if missing:
            raise ValueError(f'{b["CFBundleIdentifier"]}: missing libraries {missing}')
    if (set(KEEP.read_text().split()) | codeless) - names or expected - set(collection.entries):
        raise ValueError('Requested bundle missing from the kernel collection')
    segments = sorted((s['va'], s['va'] + s['size'], bundle, s['name']) for bundle in collection.entries
                      for s in collection.macho(bundle)['segments'] if s['size'] and s['name'] != '__LINKEDIT')
    for left, right in zip(segments, segments[1:]):
        if left[1] > right[0]:
            raise ValueError(f'Overlapping segments {left} and {right}')
    print(f'{len(collection.entries)} entries and {len(segments)} private segments; all requested bundles present')


def load_copyrights(specs, driver_root):
    upstream = [origin.parent / path.removeprefix('package/') for origin in driver_root.rglob('ORIGIN.toml')
                for path in tomllib.loads(origin.read_text()).get('paths', ())]
    metadata = {}
    for path in driver_root.rglob('*.json'):
        if any(path.is_relative_to(directory) for directory in upstream):
            continue
        descriptor = json.loads(path.read_text())
        if 'bundle' in descriptor:
            metadata[descriptor['bundle']] = descriptor
    copyrights = {}
    for path in specs:
        identifier = json.loads(path.read_text())['bundle']
        try:
            authors = metadata[identifier]['copyright']
        except KeyError:
            raise ValueError(f'{identifier}: missing copyright in local driver descriptor') from None
        if not isinstance(authors, str):
            raise ValueError(f'{identifier}: copyright must be a string')
        copyrights[identifier] = {'copyright': authors}
    return copyrights


def verify_bluetooth_stack(path, bluetooth, standin):
    """Verify the linked Bluetooth family, singleton gating, and inert hardware personalities."""
    sys.path.insert(0, str(WORK / 'scripts'))
    from fileset_kc import Kernelcache
    collection = Kernelcache(path.read_bytes())
    info = next(s for s in collection.segments if s['name'] == '__PRELINK_INFO')['sections'][0]
    start = info['fileoff']
    entries = {row['CFBundleIdentifier']: row for row in plistlib.loads(collection.data[start:start + info['size']].rstrip(b'\0'))['_PrelinkInfoDictionary']}
    executables = set(collection.entries)
    problems = []
    for bundle_id, entry in entries.items():
        absent = sorted(set(entry.get('OSBundleLibraries', {})) - set(entries))
        if absent:
            problems.append(f'{bundle_id}: unresolved library metadata {", ".join(absent)}')
    usb_profile = any(b in entries for b in ('com.unixnu.driver.PianoUsbHostStack', 'com.unixnu.driver.PianoUsbHostStackA2'))
    if standin['bundle'] not in executables:
        problems.append('native platform stand-in executable absent')
    for bundle_id in standin.get('stands_in_for', ()):
        if bundle_id in entries:
            problems.append(f'{bundle_id}: Apple-only hardware implementation was retained')
    for bundle_id, patches in bluetooth['patch_personalities'].items():
        if usb_profile and bundle_id != 'com.apple.iokit.IOBluetoothFamily':
            continue
        entry = entries.get(bundle_id)
        if entry is None:
            problems.append(f'{bundle_id}: absent from collection')
            continue
        personalities = entry.get('IOKitPersonalities', {})
        for name, props in personalities.items():
            if bundle_id == 'com.apple.iokit.IOBluetoothFamily' and name == 'IOBluetoothHCIController':
                if props.get('IOProviderClass') != 'IOResources' or props.get('IOResourceMatch') != 'Sm8750BluetoothStack':
                    problems.append('Bluetooth singleton is not gated on Sm8750BluetoothStack')
            elif props.get('IOProviderClass') != 'Sm8750BluetoothUnusedHardware':
                problems.append(f'{bundle_id}/{name}: hardware personality remains active')
        if set(personalities) != set(patches):
            problems.append(f'{bundle_id}: personality set differs from reviewed dependency closure')
    if 'com.apple.iokit.IOBluetoothFamily' not in executables:
        problems.append('BluetoothFamily executable absent (a fake personality is insufficient)')
    if problems:
        raise ValueError('\n'.join(problems))
    print('Bluetooth stack: real Family retained, singleton gated, imported hardware personalities inert')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--persistent-data', action='store_true')
    parser.add_argument('--page-profile', choices=PAGE_PROFILES, default='4k')
    args = parser.parse_args(argv)
    tools = Path('/project/tools')
    persistent = args.persistent_data
    paths = profile_paths(args.page_profile)
    objects = paths['objects']
    persistent_objects = paths['persistent_objects']
    suffix = '-persistent' if persistent else ''
    kc_suffix = f"{paths['suffix']}{suffix}"
    target = Path('/build') / f'kernelcollection{kc_suffix}.bin'
    log_path = Path('/build') / f'collection{kc_suffix}.log'
    keep = KEEP.read_text().split()
    specs = [(persistent_objects if persistent and name == 'NativeUfs' else objects) /
             (name + '.json') for name in MODULES]
    copyrights = load_copyrights(specs, Path('/project/drivers'))
    kernel = paths['kernel']
    base = INPUTS / 'desktop_collection.bin'
    with tempfile.TemporaryDirectory(dir='/build') as temp:
        staging = Path(temp)
        # The pinned builder can be shallow. Git cannot hardlink a shallow clone.
        clone_mode = '--no-local' if (WORK / '.git/shallow').is_file() else '--local'
        subprocess.run(['git', 'clone', '-q', clone_mode, WORK, staging / 'builder'], check=True)
        builder = staging / 'builder'
        for group in ('k27-kc', 'k273-kc'):
            for patch in sorted((tools / 'k27/patches' / group).glob('*.patch')):
                subprocess.run(['git', '-C', builder, 'apply', patch], check=True)
        (builder / 'configs/kc-keep.txt').write_text(KEEP.read_text())
        normalized = staging / 'desktop_collection.normalized.bin'
        subprocess.run(['python3', tools / 'k27/normalize-bluetooth-codeless.py', base, normalized], check=True)
        index = MODULES.index('Sm8750Bluetooth')
        bluetooth = json.loads(specs[index].read_text())
        bluetooth['patch_personalities'].pop('com.apple.iokit.IOUSBHostFamily', None)
        bluetooth['patch_personalities'].pop('com.apple.driver.AppleUSBHostMergeProperties', None)
        specs[index] = staging / 'Sm8750Bluetooth.json'
        specs[index].write_text(json.dumps(bluetooth))
        identity = runpy.run_path('/project/tools/project_identity.py')
        descriptors = [json.loads(path.read_text()) for path in specs]
        identifiers = {spec['bundle'] for spec in descriptors}
        for index, spec in enumerate(descriptors):
            spec['copyright'] = copyrights[spec['bundle']]['copyright']
            spec['version'] = identity['version']()
            for dependency in spec.get('libraries', {}):
                if dependency in identifiers:
                    spec['libraries'][dependency] = identity['version']()
            specs[index] = staging / (spec['name'] + '.json')
            specs[index].write_text(json.dumps(spec))
        linker = builder / 'scripts/kc-build.py'
        source = linker.read_text()
        clear_marker = (
            "    for name in kc.entries:\n"
            "        if name in keep:\n"
            "            continue\n"
            "        for segment in kc.macho(name)['segments']:\n"
            "            if segment['name'] != '__LINKEDIT' and segment['name'] != '__LINKINFO' and segment['size']:\n"
            "                at = old_off(segment['va'])\n"
            "                image[at:at + segment['size']] = bytes(segment['size'])"
        )
        clear_replacement = (
            "    keep_ranges = sorted(\n"
            "        (old_off(segment['va']), old_off(segment['va']) + segment['size'])\n"
            "        for name in keep\n"
            "        for segment in kc.macho(name)['segments']\n"
            "        if segment['name'] != '__LINKEDIT' and segment['size']\n"
            "    )\n"
            "    def _clear_unkept(start, end):\n"
            "        cursor = start\n"
            "        for lo, hi in keep_ranges:\n"
            "            if hi <= cursor:\n"
            "                continue\n"
            "            if lo >= end:\n"
            "                break\n"
            "            if lo > cursor:\n"
            "                image[cursor:lo] = bytes(lo - cursor)\n"
            "            cursor = max(cursor, hi)\n"
            "        if cursor < end:\n"
            "            image[cursor:end] = bytes(end - cursor)\n"
            "    for name in kc.entries:\n"
            "        if name in keep:\n"
            "            continue\n"
            "        for segment in kc.macho(name)['segments']:\n"
            "            if segment['name'] != '__LINKEDIT' and segment['name'] != '__LINKINFO' and segment['size']:\n"
            "                at = old_off(segment['va'])\n"
            "                _clear_unkept(at, at + segment['size'])"
        )
        if source.count(clear_marker) != 1:
            raise ValueError('Unsupported KC Step 1 clear loop')
        source = source.replace(clear_marker, clear_replacement)
        marker = "    plist['_PrelinkInfoDictionary'] = entries"
        if source.count(marker) != 1:
            raise ValueError('Unsupported KC metadata serializer')
        source = source.replace(marker,
            "    import runpy\n    runpy.run_path('/project/tools/project_identity.py')['kext_entries'](entries, "
            + repr(copyrights) + ")\n" + marker)
        linker.write_text(source)
        driver = builder / 'k27/kc-build273-piano.py'
        driver_source = driver.read_text()
        rebind_marker = ("module.KEPT_POINTER_REBINDS = [(amfi_page_shift_slot("
                         "[a for a in sys.argv[1:] if not a.startswith('-')][0]), '_k27_amfi_page_shift')]")
        if driver_source.count(rebind_marker) != 1:
            raise ValueError('Unsupported KC pointer rebind table')
        driver_source = driver_source.replace(
            rebind_marker,
            rebind_marker + "\nimport runpy as _muyu_runpy\n"
            "module.KEPT_POINTER_REBINDS += _muyu_runpy.run_path('/project/tools/build-support/collection.py')"
            "['extra_rebinds']([a for a in sys.argv[1:] if not a.startswith('-')][0], module.fileset_kc)")
        driver.write_text(driver_source)
        layout = staging / 'segments.json'
        sys.path.insert(0, str(builder / 'scripts'))
        import fileset_kc
        norm_kc = fileset_kc.Kernelcache(normalized.read_bytes())
        prelink = next(s for s in norm_kc.segments if s['name'] == '__PRELINK_INFO')['sections'][0]
        prelink_info = plistlib.loads(
            norm_kc.data[prelink['fileoff']:prelink['fileoff'] + prelink['size']].split(b'\0')[0]
        )['_PrelinkInfoDictionary']
        evict_roots = list(keep) + [lib for spec in descriptors for lib in spec.get('libraries', {})]
        stand_ins = {name for spec in descriptors for name in spec.get('stands_in_for', ())}
        evict_keep = _dependency_closure(prelink_info, evict_roots, stand_ins) & set(norm_kc.entries)
        kernel_exec = _kernel_exec_range_for_kc(kernel, norm_kc.base)
        evict(normalized, kernel_exec, evict_keep, fileset_kc=fileset_kc,
              reserved_bundles=stand_ins | {'com.apple.kernel'})
        subprocess.run(['python3', builder / 'k27/kc27-layout.py', normalized, kernel,
                        '--natives', objects], check=True)
        segments = tomllib.loads(Path('/project/pins/kernel-build.lock.toml').read_text())['mac17j_segments']
        layout.write_text(json.dumps(dict(DATA_CONST_START=segments['__DATA_CONST'], DATA_START=segments['__KLDDATA'])))
        candidate = staging / 'collection.bin'
        env = dict(os.environ, KC_NATIVE_PLACEMENT='best-fit', KC_SEGADDRS_JSON=str(layout))
        command = ['python3', builder / 'k27/kc-build273-piano.py', normalized, kernel, candidate, '--keep', *keep,
                   '--native', *specs]
        with log_path.open('w') as report:
            subprocess.run(command, env=env, check=True, stdout=report, stderr=subprocess.STDOUT)
        for line in log_path.read_text().splitlines():
            if 'problem slots' in line and not line.endswith(': 0 problem slots'):
                raise ValueError(line)
        compacted = staging / 'collection.compact.bin'
        subprocess.run(['python3', tools / 'k273/compact-kc-linkedit.py', candidate, compacted], check=True)
        compacted.replace(candidate)
        verify_bluetooth_stack(candidate, bluetooth, json.loads(specs[MODULES.index('ARMPlatformStandIn')].read_text()))
        descriptors = [json.loads(path.read_text()) for path in specs]
        readback(candidate, {s['bundle'] for s in descriptors if 'objects' in s},
                 {s['bundle'] for s in descriptors if 'objects' not in s})
        candidate.with_suffix('.natives.json').replace(target.with_suffix('.natives.json'))
        candidate.replace(target)
    print(target)


if __name__ == '__main__':
    main()
