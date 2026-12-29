#!/usr/bin/env python3
"""Checks exs's assembler (user/as) against GNU as.

Every input is assembled by both; the objects must have the same sections
with the same bytes, the same relocations, and the same global symbols.
Inputs are tests/as/*.s, plus (with --clang) every C file under user/ and
desktop/ compiled to assembly by clang, which is what exs's own C compiler
will hand the assembler.

  python3 tools/test_as.py --as build/host/as [--clang] [-v]
"""
import argparse
import glob
import os
import struct
import subprocess
import sys
import tempfile


def read_elf(path):
    data = open(path, 'rb').read()
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shnum, shstrndx = struct.unpack_from('<HH', data, 0x3C)
    secs = []
    for i in range(shnum):
        name, typ, flags, _, off, size, link, info, align, entsize = struct.unpack_from('<IIQQQQIIQQ', data, shoff + 64 * i)
        secs.append(dict(name=name, type=typ, flags=flags, off=off, size=size, link=link, info=info, align=align))
    strtab = secs[shstrndx]
    for s in secs:
        end = data.index(b'\0', strtab['off'] + s['name'])
        s['name'] = data[strtab['off'] + s['name']:end].decode()
    syms = []
    for s in secs:
        if s['type'] != 2:
            continue
        st = secs[s['link']]
        for k in range(s['size'] // 24):
            nm, info, other, shndx, value, size = struct.unpack_from('<IBBHQQ', data, s['off'] + 24 * k)
            end = data.index(b'\0', st['off'] + nm)
            syms.append(dict(name=data[st['off'] + nm:end].decode(), bind=info >> 4, type=info & 15, vis=other,
                             shndx=shndx, value=value, size=size))
    def symname(i):
        s = syms[i]
        if s['type'] == 3:  # section symbol
            return ('section', secs[s['shndx']]['name'])
        return ('sym', s['name'])
    def symloc(i):  # where a symbol is: (section, offset), to compare "sym" with "section+off"
        s = syms[i]
        if 0 < s['shndx'] < 0xff00 and s['bind'] == 0:
            return (secs[s['shndx']]['name'], s['value'])
        return None
    out = {'sections': {}, 'relocs': {}, 'globals': {}}
    for s in secs:
        if s['type'] in (1, 8, 7, 14, 15, 16) and s['name']:
            body = data[s['off']:s['off'] + s['size']] if s['type'] != 8 else b'\0' * s['size']
            out['sections'][s['name']] = (s['type'], s['flags'] & 0x477, body)
        if s['type'] == 4:
            target = secs[s['info']]['name']
            rels = []
            for k in range(s['size'] // 24):
                off, info, addend = struct.unpack_from('<QQq', data, s['off'] + 24 * k)
                si, typ = info >> 32, info & 0xffffffff
                loc = symloc(si)
                if loc and syms[si]['type'] != 3 and syms[si]['type'] != 6:
                    ref = ('section', loc[0]); addend += loc[1]  # a local label = its section + offset
                else:
                    ref = symname(si)
                rels.append((off, typ, ref, addend))
            out['relocs'][target] = sorted(rels)
    for s in syms:
        if s['bind'] != 0:
            sec = secs[s['shndx']]['name'] if 0 < s['shndx'] < 0xff00 else s['shndx'] if s['shndx'] else 'UND'
            out['globals'][s['name']] = (s['bind'], s['type'], s['vis'], sec, s['value'] if s['shndx'] else 0, s['size'])
    return out


def compare(a, b):
    """Differences between GNU's object (a) and ours (b), as text lines."""
    diffs = []
    for name in sorted(set(a['sections']) | set(b['sections'])):
        if name.startswith('.note') or name in ('.comment', '.llvm_addrsig', '.eh_frame', '.debug_line'):
            continue
        x, y = a['sections'].get(name), b['sections'].get(name)
        if not x or not y:
            if (x and (x[2] or x[0] == 8 and len(x[2]))) or (y and y[2]):
                diffs.append(f'section {name}: only in {"GNU as" if x else "ours"}')
            continue
        if x[0] != y[0] or x[1] != y[1]:
            diffs.append(f'section {name}: type/flags {x[0]}/{x[1]:#x} vs {y[0]}/{y[1]:#x}')
        if x[2] != y[2]:
            n = next((i for i in range(min(len(x[2]), len(y[2]))) if x[2][i] != y[2][i]), min(len(x[2]), len(y[2])))
            diffs.append(f'section {name}: bytes differ at {n:#x} (sizes {len(x[2])} vs {len(y[2])}): '
                         f'{x[2][n:n+12].hex()} vs {y[2][n:n+12].hex()}')
        ra, rb = a['relocs'].get(name, []), b['relocs'].get(name, [])
        # GNU as and we may pick PC32 or PLT32 for the same call; both link the same
        norm = lambda r: [(o, 2 if t == 4 else t, s, ad) for (o, t, s, ad) in r]
        if norm(ra) != norm(rb):
            only_a = [r for r in norm(ra) if r not in norm(rb)][:3]
            only_b = [r for r in norm(rb) if r not in norm(ra)][:3]
            diffs.append(f'relocations in {name} differ: GNU {only_a} ours {only_b}')
    ga, gb = a['globals'], b['globals']
    for n in sorted(set(ga) | set(gb)):
        if ga.get(n) != gb.get(n):
            diffs.append(f'global {n}: {ga.get(n)} vs {gb.get(n)}')
    return diffs


def check(asm, src, tmp, verbose):
    gnu, ours = os.path.join(tmp, 'gnu.o'), os.path.join(tmp, 'ours.o')
    r = subprocess.run(['as', '--64', '-o', gnu, src], capture_output=True, text=True)
    if r.returncode:
        return [f'GNU as failed: {r.stderr.strip()[:300]}']
    r = subprocess.run([asm, '-o', ours, src], capture_output=True, text=True)
    if r.returncode:
        return [f'as failed: {r.stderr.strip()[:600]}']
    return compare(read_elf(gnu), read_elf(ours))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--as', dest='asm', required=True)
    ap.add_argument('--clang', action='store_true', help='also assemble clang -S output of the exs C sources')
    ap.add_argument('-v', action='store_true')
    args = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    failed = total = 0
    with tempfile.TemporaryDirectory() as tmp:
        inputs = sorted(glob.glob(os.path.join(root, 'tests/as/*.s')))
        labels = {}
        if args.clang:
            user = ['-std=gnu11', '-fno-stack-protector', '-fno-pic', '-fno-pie', '-nostdlibinc',
                    '-isystem', 'libc/include', '-I', 'ui/include', '-I', 'ui/fonts', '-I', 'include']
            kernel = ['-std=gnu11', '-ffreestanding', '-fno-stack-protector', '-fno-pic', '-fno-pie', '-fno-builtin',
                      '-mcmodel=kernel', '-mno-red-zone', '-mno-mmx', '-mno-sse', '-mno-sse2', '-fno-omit-frame-pointer',
                      '-I', 'include', '-I', 'kernel']
            groups = [('user/bin/*.c', user), ('user/pkg/*.c', user), ('desktop/apps/*.c', user),
                      ('desktop/exsd/*.c', user), ('ui/src/*.c', user), ('java/vm/*.c', user), ('compat/win/*.c', user),
                      ('libc/src/*.c', user + ['-ffreestanding', '-fno-builtin']), ('packages/*/src/*.c', user),
                      ('kernel/**/*.c', kernel)]
            i = 0
            for pattern, flags in groups:
                for c in sorted(glob.glob(os.path.join(root, pattern), recursive=True)):
                    for opt in ('-O0', '-O2'):
                        i += 1
                        s = os.path.join(tmp, f'c{i}.s')
                        r = subprocess.run(['clang', '-target', 'x86_64-unknown-none-elf', opt, '-S', '-w', '-fno-addrsig',
                                            '-fno-asynchronous-unwind-tables', *flags, c, '-o', s],
                                           capture_output=True, cwd=root)
                        if r.returncode == 0:
                            inputs.append(s)
                            labels[s] = f'{os.path.relpath(c, root)} {opt}'
                        elif args.v:
                            print(f'(clang could not compile {os.path.relpath(c, root)})')
        for src in inputs:
            total += 1
            label = labels.get(src, os.path.relpath(src, root))
            diffs = check(args.asm, src, tmp, args.v)
            if diffs:
                failed += 1
                print(f'FAIL {label}')
                for d in diffs[:8]:
                    print('   ', d)
            elif args.v:
                print(f'ok   {label}')
    print(f'{total - failed} of {total} match GNU as')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
