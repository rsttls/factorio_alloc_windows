#!/usr/bin/env python3
"""No code of the game may jump into the middle of the bytes which a patch replaces.
Usage: python tests/hook_targets.py path/to/factorio.exe [...]
Windows only. Needs build/version_test.dll from tests/build.cmd and dumpbin of Visual Studio, set
DUMPBIN if it is not found. FLAGS="FA_X=2 ..." adds settings.

The real game prints all patched sites (--version in a private directory). The search for jumps
into them starts from the bytes and not from a disassembly of the whole program, which gets lost
in the jump tables between the functions. Every position that could be a direct branch into
replaced bytes is a candidate, and dumpbin then tells if the function has an instruction there.
Jump tables of MSVC hold 32-bit offsets from the image base, so the same is done for each dword."""
import bisect, ctypes, glob, os, re, shutil, struct, subprocess, sys, tempfile

here = os.path.dirname(os.path.realpath(__file__))
lib = os.environ.get('FA_TEST_LIB', os.path.join(here, 'build', 'version_test.dll'))
INSN = re.compile(r'^\s+([0-9A-F]{16}): (\S+)(?:\s+(.*))?$')
fail = 0


def find_dumpbin():
    found = os.environ.get('DUMPBIN') or shutil.which('dumpbin')
    if not found:
        found = sorted(glob.glob(os.path.expandvars(
            r'%ProgramFiles%\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe')))
        found = found and found[-1]
    return found or sys.exit('FAIL dumpbin not found, set DUMPBIN')


def installed(exe):
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as home:
        bin_dir = os.path.join(home, 'bin', 'x64')
        os.makedirs(bin_dir)
        shutil.copy(exe, os.path.join(bin_dir, 'factorio.exe'))
        shutil.copy(lib, os.path.join(bin_dir, 'version.dll'))
        for extra in ('steam_api64.dll',):
            if os.path.exists(os.path.join(os.path.dirname(exe), extra)):
                shutil.copy(os.path.join(os.path.dirname(exe), extra), bin_dir)
        env = {k: v for k, v in os.environ.items() if not k.startswith('FA_')}
        env.update(TEMP=home, TMP=home, FA_POOL_GB='-1', FA_ALL_OPT='1', FA_TEST_HOOK_SITES='1', FA_STATS_LOG='0')
        env.update(a.split('=', 1) for a in os.environ.get('FLAGS', '').split())
        out = subprocess.run([os.path.join(bin_dir, 'factorio.exe'), '--version'], env=env, cwd=bin_dir,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60).stdout.decode(errors='replace')
    sites = {int(a, 16): int(n) for a, n in re.findall(r'\[FA HOOK SITE\] 0x(\w+) (\d+) code', out)}
    version = re.search(r'Version: .*', out)
    if not sites or not version:
        sys.exit(f'FAIL {exe} reports no sites, is {lib} the test build?\n{out[:500]}')
    return sites, version[0].strip(), [l for l in out.splitlines() if 'warn' in l]


class Image:
    def __init__(self, exe):
        self.raw = raw = open(exe, 'rb').read()
        pe = struct.unpack_from('<I', raw, 60)[0]
        n, opt = struct.unpack_from('<H', raw, pe + 6)[0], struct.unpack_from('<H', raw, pe + 20)[0]
        self.base = struct.unpack_from('<Q', raw, pe + 48)[0]
        self.sections = {}
        for i in range(n):
            s = pe + 24 + opt + 40 * i
            vs, va, rs, ro = struct.unpack_from('<IIII', raw, s + 8)
            self.sections[raw[s:s + 8].rstrip(b'\0').decode()] = (va, ro, min(vs, rs))
        va, size = struct.unpack_from('<II', raw, pe + 24 + 112 + 8 * 3)
        self.entries = []               # (begin, end, begin of the function), chained parts resolved
        for off in range(self.offset(va), self.offset(va) + size, 12):
            b, e, u = struct.unpack_from('<III', raw, off)
            if not b:
                continue
            first = b
            for _ in range(32):
                o = self.offset(u)
                if not raw[o] >> 3 & 4:             # UNW_FLAG_CHAININFO
                    break
                first, _, u = struct.unpack_from('<III', raw, o + 4 + 2 * ((raw[o + 2] + 1) & ~1))
            self.entries.append((b, e, first))
        self.entries.sort()
        self.begins = [e[0] for e in self.entries]

    def offset(self, rva):
        for va, ro, size in self.sections.values():
            if va <= rva < va + size:
                return ro + rva - va
        raise ValueError(hex(rva))

    def part(self, rva):
        """Range of .pdata around rva, or the bounds of a leaf function without unwind info. Those
        start at a multiple of 16 behind padding."""
        k = bisect.bisect_right(self.begins, rva) - 1
        if k >= 0 and rva < self.entries[k][1]:
            return self.entries[k]
        va, ro, size = self.sections['.text']
        if not va <= rva < va + size:
            return None
        low = self.entries[k][1] if k >= 0 else va
        high = self.begins[k + 1] if k + 1 < len(self.begins) else va + size
        start = rva & ~15
        while start > low and self.raw[ro + start - va - 1] != 0xcc:
            start -= 16
        start = max(start, low)
        end = self.raw.find(b'\xcc\xcc', ro + rva - va, ro + high - va)
        return (start, high if end < 0 else end - ro + va, start)


class Names:
    """Function names from factorio.pdb next to the program, only for the report"""
    sessions = 0

    class Info(ctypes.Structure):
        _fields_ = [('SizeOfStruct', ctypes.c_uint32), ('TypeIndex', ctypes.c_uint32), ('Reserved', ctypes.c_uint64 * 2),
                    ('Index', ctypes.c_uint32), ('Size', ctypes.c_uint32), ('ModBase', ctypes.c_uint64),
                    ('Flags', ctypes.c_uint32), ('Value', ctypes.c_uint64), ('Address', ctypes.c_uint64),
                    ('Register', ctypes.c_uint32), ('Scope', ctypes.c_uint32), ('Tag', ctypes.c_uint32),
                    ('NameLen', ctypes.c_uint32), ('MaxNameLen', ctypes.c_uint32), ('Name', ctypes.c_char * 512)]

    def __init__(self, exe, base):
        self.base, self.ok = base, False
        if not os.path.exists(os.path.join(os.path.dirname(exe), 'factorio.pdb')):
            return
        Names.sessions += 1
        self.dll, self.handle = ctypes.WinDLL('dbghelp'), ctypes.c_void_p(Names.sessions)
        self.dll.SymSetOptions(0x2)                 # undecorated names
        self.dll.SymInitialize.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
        self.dll.SymLoadModuleEx.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                                             ctypes.c_uint64, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32]
        self.dll.SymLoadModuleEx.restype = ctypes.c_uint64
        self.dll.SymFromAddr.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64), ctypes.c_void_p]
        self.ok = bool(self.dll.SymInitialize(self.handle, os.path.dirname(exe).encode('mbcs'), 0) and
                       self.dll.SymLoadModuleEx(self.handle, None, exe.encode('mbcs'), None, base, 0, None, 0))

    def __call__(self, rva):
        info, off = self.Info(SizeOfStruct=88, MaxNameLen=511), ctypes.c_uint64()
        if not self.ok or not self.dll.SymFromAddr(self.handle, self.base + rva, ctypes.byref(off), ctypes.byref(info)):
            return f'{rva:#x}'
        return f'{info.Name.decode(errors="replace")[:100]}+{off.value:#x}'


def main(exe, dumpbin):
    global fail
    exe = os.path.realpath(exe)
    sites, version, warnings = installed(exe)
    img = Image(exe)
    name = Names(exe, img.base)
    inside = {a + i: a for a, n in sites.items() for i in range(1, n)}
    entry = set(sites)
    va, ro, size = img.sections['.text']
    text = img.raw[ro:ro + size]

    listing = {}

    def decoded(rva):
        """Instructions of the function part around rva"""
        part = img.part(rva)
        if not part:
            return None
        if part not in listing:
            out = subprocess.run([dumpbin, '/nologo', '/disasm:nobytes', exe,
                                  f'/range:{img.base + part[0]:#x},{img.base + part[1] - 1:#x}'],
                                 stdout=subprocess.PIPE, check=True).stdout.decode(errors='replace')
            rows = (INSN.match(l) for l in out.splitlines())
            listing[part] = {int(m[1], 16) - img.base: (m[2], m[3] or '') for m in rows if m}
        return listing[part]

    found, checked = [], 0                      # (position, target, kind)
    for m in re.finditer(rb'[\xe8\xe9]|\x0f(?=[\x80-\x8f])', text):
        i = m.start() + (2 if text[m.start()] == 15 else 1)
        if i + 4 > size:
            continue
        checked += 1
        to = va + i + 4 + struct.unpack_from('<i', text, i)[0]
        if to in inside or to in entry:
            found.append((va + m.start(), to, 'branch'))
    for to in list(inside) + list(entry):       # short branches are at most 128 bytes away
        for at in range(max(va, to - 129), min(va + size - 1, to + 127)):
            op = text[at - va]
            if (op & 0xf0 == 0x70 or op == 0xeb or 0xe0 <= op <= 0xe3) and \
                    at + 2 + struct.unpack_from('<b', text, at + 1 - va)[0] == to:
                found.append((at, to, 'branch'))
    for i, (to,) in enumerate(struct.iter_unpack('<I', text[:size & ~3])):
        if to in inside or to in entry:
            found.append((va + 4 * i, to, 'table'))

    hits, heads = [], []
    for at, to, kind in found:
        site = inside.get(to, to)
        if site <= at < site + sites[site]:
            continue                            # replaced itself
        part, target, code = img.part(at), img.part(to), decoded(at) or {}
        if kind == 'branch':
            if at not in code or not re.match(r'j|call|loop|xbegin', code[at][0]):
                continue                        # in the middle of an instruction
        else:
            # The neighbours in a jump table lead into the same function
            near = [struct.unpack_from('<I', text, at - va + d)[0] for d in (-4, 4) if 0 <= at - va + d < size - 3]
            if not any((img.part(x) or (0, 0, -1))[2] == target[2] for x in near):
                continue
        if to in inside:
            hits.append((at, to, kind))
        elif kind == 'table' or (part and target and part[2] == target[2] and code[at][0] != 'call'):
            heads.append((at, to, kind))

    bad = []
    for a in sorted(sites):
        code = decoded(a)
        if a not in (code or {}):
            bad.append(a)
    parts = {(img.part(a) or (a, a, a))[2] for a in sites}
    print(f'{exe}\n  {version}, {len(sites)} sites in {len(parts)} functions, {checked} near branch candidates, '
          f'{len(hits)} lead into replaced bytes')
    for w in warnings:
        print('  ' + w)
    for at, to, kind in hits:
        print(f'  FAIL {kind} at {at:#x} ({name(at)}) leads to {to:#x}, {to - inside[to]} bytes into the '
              f'{sites[inside[to]]} of {name(inside[to])}')
    for a in bad:
        print(f'  FAIL site {a:#x} ({name(a)}) is not the start of an instruction')
    for at, to, kind in heads:
        print(f'  note: {kind} at {at:#x} leads to the start of a site in its own function, {name(to)}')
    if os.environ.get('VERBOSE'):
        for a in sorted(sites):
            print(f'  site {a:#x} {sites[a]:2} {name(a)}')
    fail |= bool(hits or bad or checked < 100000)


if __name__ == '__main__':
    tool = find_dumpbin()
    for path in sys.argv[1:] or sys.exit(__doc__):
        main(path, tool)
    print('FAIL hook_targets' if fail else 'PASS hook_targets')
    sys.exit(fail)
