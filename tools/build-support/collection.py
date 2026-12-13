#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link Xiaomi Pad 7 Pro (muyu) Phase 1A MVP native kexts into the 27.3 kernel collection."""
import json
import os
from pathlib import Path
import plistlib
import runpy
import subprocess
import sys
import tempfile
import tomllib

WORK = Path.cwd()
INPUTS = Path('/build/driver-inputs')
OBJECTS = Path('/build/native-kexts')
KEEP = Path('/project/kernel/config/desktop-kc-keep.txt')
MODULES = ('ARMPlatformStandIn', 'NativeUfs', 'NativeRamBlock', 'PianoDpu',
           'NativeGopDisplay', 'PianoNullEthernet', 'SoftwareAES', 'MuyuTouch', 'MuyuGpu',
           'PianoWifi', 'PianoWifiEthernet')

SANDBOX = 'com.apple.security.sandbox'
SANDBOX_SYSCTLBYNAME = '_k27_sandbox_sysctlbyname'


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
                for path in tomllib.loads(origin.read_text())['paths']]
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


def main():
    native = INPUTS / 'native'
    persistent = sys.argv[1:] == ['--persistent-data']
    suffix = '-persistent' if persistent else ''
    target = Path('/build') / f'kernelcollection{suffix}.bin'
    keep = KEEP.read_text().split()
    specs = [(Path('/build/persistent-kexts') if persistent and name == 'NativeUfs' else OBJECTS) /
             (name + '.json') for name in MODULES]
    copyrights = load_copyrights(specs, Path('/project/drivers'))
    kernel = WORK / 'out/k27/kernel.macho'
    base = INPUTS / 'desktop_collection.bin'
    with tempfile.TemporaryDirectory(dir='/build') as temp:
        staging = Path(temp)
        subprocess.run(['git', 'clone', '-q', '--local', WORK, staging / 'builder'], check=True)
        builder = staging / 'builder'
        for group in ('k27-kc', 'k273-kc'):
            for patch in sorted((native / 'patches' / group).glob('*.patch')):
                subprocess.run(['git', '-C', builder, 'apply', patch], check=True)
        (builder / 'configs/kc-keep.txt').write_text(KEEP.read_text())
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
        subprocess.run(['python3', builder / 'k27/kc27-layout.py', base, kernel,
                        '--natives', OBJECTS], check=True)
        segments = tomllib.loads(Path('/project/pins/kernel-build.lock.toml').read_text())['mac17j_segments']
        layout.write_text(json.dumps(dict(DATA_CONST_START=segments['__DATA_CONST'], DATA_START=segments['__KLDDATA'])))
        candidate = staging / 'collection.bin'
        env = dict(os.environ, KC_NATIVE_PLACEMENT='best-fit', KC_SEGADDRS_JSON=str(layout))
        command = ['python3', builder / 'k27/kc-build273-piano.py', base, kernel, candidate, '--keep', *keep,
                   '--native', *specs]
        with (Path('/build') / f'collection{suffix}.log').open('w') as report:
            subprocess.run(command, env=env, check=True, stdout=report, stderr=subprocess.STDOUT)
        for line in (Path('/build') / f'collection{suffix}.log').read_text().splitlines():
            if 'problem slots' in line and not line.endswith(': 0 problem slots'):
                raise ValueError(line)
        compacted = staging / 'collection.compact.bin'
        subprocess.run(['python3', native / 'tooling/k273/compact-kc-linkedit.py', candidate, compacted], check=True)
        compacted.replace(candidate)
        descriptors = [json.loads(path.read_text()) for path in specs]
        readback(candidate, {s['bundle'] for s in descriptors if 'objects' in s},
                 {s['bundle'] for s in descriptors if 'objects' not in s})
        candidate.with_suffix('.natives.json').replace(target.with_suffix('.natives.json'))
        candidate.replace(target)
    print(target)


if __name__ == '__main__':
    main()
