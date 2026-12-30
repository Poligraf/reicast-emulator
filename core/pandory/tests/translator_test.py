#!/usr/bin/env python3
"""translator_test.py ELF BIOSDIR GAME WORK [--seeds 1-6] [--tests 2500] [--other ELF2] [--sdk /opt/pandorydx]: thousands of random pieces of SH4 code through the
ARM translator under qemu and through the exact interpreter; all registers and 1 MB of memory must be the same (two NaNs count as the same).
--other: the same with the approximating operations as well, against another build of the translator, bit for bit.
ELF: build.sh arm --out DIR CXX="...arm-linux-gnueabihf-g++ -DREC_TEST". GAME: any disc, it is not started. BREAK=<n> in the environment changes one
instruction of the translator's program only, in piece n: the test must find it."""
import argparse, concurrent.futures as cf, os, random, shutil, struct, subprocess, sys
from pathlib import Path
CODE, RES, SCR, TAB = 0x010000, 0x200000, 0x400000, 0x700000; REGS = 14; WORDS = 14 + 5 + 32
class Piece:
    def __init__(s, r, approx): s.r, s.c, s.lit, s.off, s.approx, s.sz = r, [], [], [r.randrange(64, 192) * 8 for _ in range(6)], approx, 0
    def e(s, *w): s.c += w
    def ptr(s, size, need=0, step=0):
        """a pointer register (r8-r13) that is aligned for this and stays inside its window"""
        l = [p for p in range(6) if s.off[p] % size == 0 and 0 <= s.off[p] + min(step, 0) and s.off[p] + max(step, 0) + need < 1984]
        return s.r.choice(l) if l else None
    def op(s, loop=1):
        r = s.r; n, m = r.randrange(8), r.randrange(REGS); nm = n << 8 | m << 4; fn, fm = r.randrange(16), r.randrange(16); f = fn << 8 | fm << 4; k = r.random()
        if k < .40:
            s.e(r.choice([0x6003, 0x6003, 0x300C, 0x300C, 0x3008, 0x2009, 0x200B, 0x200A, 0x6007, 0x600B, 0x600C, 0x600C, 0x600D, 0x600E, 0x600F, 0x6008, 0x6009, 0x200D, 0x400C, 0x400D, 0x300E, 0x300A, 0x600A]) | nm)
        elif k < .52: s.e(r.choice([0xE000, 0x7000, 0x7000]) | n << 8 | r.randrange(256))
        elif k < .60: s.e(r.choice([0x4000, 0x4001, 0x4020, 0x4021, 0x4008, 0x4018, 0x4028, 0x4009, 0x4019, 0x4029, 0x4004, 0x4005, 0x4024, 0x4025, 0x0029, 0x4010]) | n << 8)
        elif k < .67: s.e(r.choice([r.choice([0x3000, 0x3002, 0x3003, 0x3006, 0x3007, 0x2008, 0x200C]) | nm, r.choice([0x4011, 0x4015]) | n << 8, r.choice([0xC800, 0xC900, 0xCA00, 0xCB00, 0x8800]) | r.randrange(256), 0x0008, 0x0018]))
        elif k < .73: s.e(r.choice([0x0007 | nm, 0x200F | nm, 0x200E | nm, 0x300D | nm, 0x3005 | nm, 0x001A | n << 8, 0x000A | n << 8, 0x401A | m << 8, 0x400A | m << 8]))
        elif k < .75: s.e(r.choice([0x2007 | nm, 0x0019, 0x3004 | nm, 0x300F | nm, 0x300B | nm]))      # division steps; addv and subv go to the interpreter
        elif k < .90: s.mem(n, m, fn, fm, loop)
        elif s.sz: s.e(0xF00C | f)                                                                   # pairs, also of the other bank
        else:
            l = [0xF000 | f, 0xF001 | f, 0xF002 | f, 0xF00C | f, 0xF004 | f, 0xF005 | f, 0xF04D | fn << 8, 0xF05D | fn << 8, 0xF08D | fn << 8, 0xF09D | fn << 8, 0xF01D | fm << 8, 0xF00D | fn << 8, 0xF02D | fn << 8, 0xF03D | fn << 8]
            if s.approx: l += [0xF00E | f, 0xF1FD | (fn >> 2) << 10, 0xF1FD | (fn >> 2) << 10, 0xF0ED | (fn >> 2) << 10 | (fm >> 2) << 8, 0xF07D | fn << 8, 0xF06D | fn << 8, 0xF003 | f]
            s.e(r.choice(l))
    def mem(s, n, m, fn, fm, loop):
        r = s.r; kind = r.randrange(8); sz = r.choice([0, 0, 1, 2, 2]) if loop == 1 else 2; b = 1 << sz
        if kind == 7 or s.sz:                                                                       # floating point
            w = 8 if s.sz else 4; g = r.randrange(4)
            if s.sz: fn &= 15; fm &= 15
            p = s.ptr(w, w, 0 if g < 2 else (w if g == 2 else -w) * loop)
            if p is None: return
            q = p + 8
            if g == 0: s.e(0xF008 | fn << 8 | q << 4)
            elif g == 1: s.e(0xF00A | q << 8 | fm << 4)
            elif g == 2: s.e(0xF009 | fn << 8 | q << 4); s.off[p] += w * loop
            else: s.e(0xF00B | q << 8 | fm << 4); s.off[p] -= w * loop
            return
        step = b * loop if kind == 2 else -b * loop if kind == 3 else 0; p = s.ptr(b, 64, step)
        if p is None: return
        q = p + 8; d = r.randrange(16)
        if kind == 0: s.e(0x6000 | sz | n << 8 | q << 4)
        elif kind == 1: s.e(0x2000 | sz | q << 8 | m << 4)
        elif kind == 2: s.e(0x6004 | sz | n << 8 | q << 4); s.off[p] += step
        elif kind == 3:
            if m == q: return
            s.e(0x2004 | sz | q << 8 | m << 4); s.off[p] += step
        elif kind == 4: s.e({2: 0x5000 | n << 8 | q << 4 | d, 1: 0x8500 | q << 4 | d, 0: 0x8400 | q << 4 | d}[sz])
        elif kind == 5: s.e({2: 0x1000 | q << 8 | m << 4 | d, 1: 0x8100 | q << 4 | d, 0: 0x8000 | q << 4 | d}[sz])
        else: s.e(0xE000 | r.randrange(0, 64, b), r.choice([0x000C | sz | n << 8 | q << 4, 0x0004 | sz | q << 8 | m << 4]))
    def body(s):
        r = s.r
        for _ in range(r.choice([1, 1, 2, 3])):
            for _ in range(r.choice([3, 8, 15, 30, 50])):
                if r.random() < .02: s.e(0xF3FD); s.sz ^= 1
                if r.random() < .01: s.e(0xFBFD)
                if r.random() < .05: s.lit.append((len(s.c), r.choice([r.getrandbits(32), r.randrange(256), 0xFFFFFFFF]))); s.e(0xD000 | r.randrange(8) << 8)
                s.op()
            k = r.random()
            if k < .3:                                                                              # over some instructions, with and without a delay slot
                at = len(s.c); slot = r.random() < .5; s.e(0); keep = list(s.off)
                if slot: s.e(0x7000 | r.randrange(8) << 8 | r.randrange(256))
                st = len(s.c)
                for _ in range(r.randrange(1, 5)): s.e(r.choice([0x300C, 0x6003, 0x200A]) | r.randrange(8) << 8 | r.randrange(REGS) << 4)
                s.c[at] = r.choice([0x8D00, 0x8F00] if slot else [0x8900, 0x8B00]) | (len(s.c) - at - 2)
            elif k < .6:                                                                            # a counted loop: r7 counts
                c = r.randrange(2, 9); s.e(0xE700 | c); st = len(s.c)
                for _ in range(r.randrange(2, 14)):
                    a, o, z = len(s.c), list(s.off), len(s.lit); s.op(c)
                    if any(w >> 8 & 15 == 7 and (w >> 12 in (0, 3, 4, 5, 6, 7, 14) or w >> 12 == 2 and w & 15 > 8) for w in s.c[a:]): del s.c[a:]; s.off = o
                if r.random() < .5: s.e(0x4710, 0x8B00 | (st - len(s.c) - 3) & 255)
                else: s.e(0x4710, 0x8F00 | (st - len(s.c) - 3) & 255, 0x7000 | r.randrange(7) << 8 | r.randrange(256))
            elif k < .70:                                                                           # a long loop with few registers: the timer comes in between, values stay in registers
                g = r.sample([0, 1, 2, 3, 4, 5, 6, 8, 9, 10], r.choice([3, 4, 5])); w = [x for x in g if x < 7] or [0]; s.e(0xE700 | r.randrange(40, 128), 0x4708); st = len(s.c)
                for _ in range(r.randrange(3, 16)): s.e(r.choice([0x6003, 0x300C, 0x3008, 0x200A, 0x200B, 0x600C, 0x600B, 0x6008]) | r.choice(w) << 8 | r.choice(g) << 4)
                s.e(0x4710, 0x8B00 | (st - len(s.c) - 3) & 255)
            elif k < .78: s.e(0xA000, 0x7000 | r.randrange(8) << 8 | r.randrange(256))              # bra to the next instruction but one, slot
            elif k < .87 and not s.sz:                                                              # a jump to an address that comes from memory
                p = s.ptr(4, 64)
                if p is not None: s.lit.append((len(s.c), 'here+5')); s.e(0xD000, 0x2002 | (p + 8) << 8, 0x6002 | (p + 8) << 4, 0x402B, 0x7000 | r.randrange(1, 8) << 8 | r.randrange(256))
        if s.sz: s.e(0xF3FD)
    def words(s, addr):
        """prologue, body, epilogue, constants"""
        pre = [0x60F6 | n << 8 for n in range(REGS)] + [0x4F16, 0x4F06, 0x4F56] + [0xF0F9 | n << 8 for n in range(16)] + [0xFBFD] + [0xF0F9 | n << 8 for n in range(16)] + [0xFBFD]
        if s.r.random() < .5: pre += [0xA000, 9]
        post = []
        for n in range(REGS): post += [0x2E02 | n << 4, 0x7E04]
        post += [0x0029, 0x2E02, 0x7E04, 0x001A, 0x2E02, 0x7E04, 0x000A, 0x2E02, 0x7E04, 0x005A, 0x2E02, 0x7E04, 0x2EF2, 0x7E04]
        for b in range(2):
            for n in range(16): post += [0xFE0A | n << 4, 0x7E04]
            post += [0xFBFD]
        c = pre + s.c + post; pool = s.lit; at = len(c) + 2; at += (addr // 2 + at) & 1; end = at + 2 * len(pool)
        c += [0xA000 | (end - len(c) - 2) & 0xFFF, 9]; c += [9] * (at - len(c))
        for i, (o, v) in enumerate(pool):
            o += len(pre); pc = addr + o * 2
            if v == 'here+5': v = 0x8C000000 | (pc + 10)
            d = (addr + (at + 2 * i) * 2 - ((pc & ~3) + 4)) // 4
            if not 0 <= d < 256: return None
            c[o] |= d; c += [v & 0xFFFF, v >> 16]
        return c
def program(seed, tests, approx, brk=None):
    r = random.Random(seed); ram = bytearray(0xA00000); a = CODE; tab = TAB; index = []
    def put(w): nonlocal a; struct.pack_into(f'<{len(w)}H', ram, a, *w); a += 2 * len(w)
    put([0xDE01, 0xDF02, 0xA004, 9]); struct.pack_into('<II', ram, a, 0x8C000000 | RES, 0x8C000000 | TAB); a += 8          # r14: results, r15: what each piece starts with
    ram[SCR:SCR + 0x100000] = r.randbytes(0x100000)
    for n in range(tests):
        while True:
            p = Piece(r, approx); win = SCR + r.randrange(500) * 2048; start = list(p.off); p.body(); w = p.words(a)
            if w: break
        if a + 2 * len(w) > RES - 64: break
        if brk == n: k = 52 + r.randrange(max(1, len(p.c))); w[k] = 0x7001 if w[k] >> 12 == 7 else 0x7101
        index.append((a, a + 2 * len(w))); put(w)
        t = [r.choice([r.getrandbits(32), r.randrange(-300, 300) & 0xFFFFFFFF]) for _ in range(8)] + [0x8C000000 | win + o for o in start] + [r.getrandbits(32), r.getrandbits(32), r.getrandbits(32)]
        struct.pack_into(f'<{len(t)}I', ram, tab, *t); tab += 4 * len(t); struct.pack_into('<32f', ram, tab, *[r.choice([0., 1., -1., r.uniform(-100, 100), r.uniform(-2, 2)]) for _ in range(32)]); tab += 128
    if a & 2: put([9])
    put([0xD002, 0xD103, 0x2012, 0xAFFE, 9, 9]); struct.pack_into('<II', ram, a, 0x8C00FF00, 0x600DF00D)
    return bytes(ram[CODE:]), index
def run(a, elf, name, prog, rec):
    d = a.work / name; shutil.rmtree(d, ignore_errors=True); (d / 'data').mkdir(parents=True); (d / 'p').write_bytes(prog)
    for f in ('dc_boot.bin', 'dc_flash.bin'): shutil.copy(a.bios / f, d / 'data')
    env = dict(os.environ, REICAST_DATA=str(d), PANDORY_NO_GL='1', PANDORY_PIN='0', SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='disk', SDL_DISKAUDIOFILE='/dev/null', PANDORY_SH4TEST=f'{d}/p:{d}/out')
    c = ['qemu-arm-static', '-L', f'{a.sdk}/ports/.sysroot', '-E', f'LD_LIBRARY_PATH={a.sdk}/libraries_from_pandoradx', str(elf), '-config', f'config:image={a.game}', '-config', 'config:aica.LimitFPS=0', '-config', f'config:Dynarec.Enabled={int(rec)}']
    with open(d / 'log', 'wb') as log:
        try: rc = subprocess.run(c, env=env, cwd=d, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, timeout=60).returncode
        except subprocess.TimeoutExpired: rc = 'timeout'
    return (d / 'out').read_bytes() if (d / 'out').exists() else f'{name}: no result ({rc}), see {d}/log'
def differ(x, y, index, bits):
    if isinstance(x, str) or isinstance(y, str): return [x if isinstance(x, str) else y]
    out = []; nan = lambda v: v & 0x7FFFFFFF > 0x7F800000
    n = len(index) * WORDS; X, Y = struct.unpack(f'<{n}I', x[:n * 4]), struct.unpack(f'<{n}I', y[:n * 4]); names = [f'r{i}' for i in range(14)] + ['T', 'macl', 'mach', 'fpul', 'r15'] + [f'fr{i}' for i in range(16)] + [f'xf{i}' for i in range(16)]
    for i in range(n):
        if X[i] != Y[i] and (bits or not (nan(X[i]) and nan(Y[i]))): out.append(f'piece {i // WORDS} at {0x8C000000 | index[i // WORDS][0]:08X}: {names[i % WORDS]} {X[i]:08X} instead of {Y[i]:08X}')
    if len(out) == 0:
        o = SCR - RES; U, V = struct.unpack('<262144I', x[o:o + 0x100000]), struct.unpack('<262144I', y[o:o + 0x100000])
        out += [f'memory {0x8C000000 | SCR + i * 4:08X}: {p:08X} instead of {q:08X}' for i, (p, q) in enumerate(zip(U, V)) if p != q and (bits or not (nan(p) and nan(q)))]
    return out
def main():
    p = argparse.ArgumentParser(); P = lambda s: Path(s).resolve()
    for n in ('elf', 'bios', 'game', 'work'): p.add_argument(n, type=P)
    p.add_argument('--other', type=P); p.add_argument('--seeds', default='1-4'); p.add_argument('--tests', type=int, default=2500); p.add_argument('--sdk', default='/opt/pandorydx'); a = p.parse_args(); a.work.mkdir(parents=True, exist_ok=True)
    lo, _, hi = a.seeds.partition('-'); brk = int(os.environ['BREAK']) if 'BREAK' in os.environ else None
    def one(seed):
        prog, index = program(seed, a.tests, bool(a.other)); mine = program(seed, a.tests, bool(a.other), brk)[0] if brk is not None else prog
        with cf.ThreadPoolExecutor(2) as x: r, e = x.submit(run, a, a.elf, f'{seed}-new', mine, True), x.submit(run, a, a.other or a.elf, f'{seed}-ref', prog, bool(a.other)); r, e = r.result(), e.result()
        d = differ(r, e, index, bool(a.other)); print(f'seed {seed}: {len(index)} pieces,', 'ALL THE SAME' if not d else f'{len(d)} DIFFERENCES', flush=True)
        for l in d[:6]: print('   ', l, flush=True)
        return bool(d)
    with cf.ThreadPoolExecutor(4) as x: bad = sum(x.map(one, range(int(lo), int(hi or lo) + 1)))
    print('translator_test:', f'{bad} seeds BROKEN' if bad else 'ok'); sys.exit(bad != 0)
if __name__ == '__main__': main()
