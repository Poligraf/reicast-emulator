#!/usr/bin/env python3
"""library_test.py: plays every game of a folder for some minutes with the same made-up button presses, nobody watching, and lists what looks wrong.
  library_test.py GAMES WORK --bios DIR --pc reicast.elf [--arm reicast.elf --sdk /opt/pandorydx] [--minutes 4] [--jobs 3] [--only TEXT] [--again]
GAMES is only read: .chd .cue .gdi, also inside .7z and .zip (unpacked to WORK one at a time, removed again). Needs Pillow; 7z for archives.
Each game runs with the translator and with the exact interpreter on this PC, and with the cabinet's program under qemu (no picture there).
WORK/report.txt: one line for a game, the suspicious ones first. WORK/<game>.jpg: pictures, translator above, interpreter below, then the pairs that
differ most. A stopped test goes on where it was. Not found here: speed, sound, what only the Mali does, anything deep in a game."""
import argparse, concurrent.futures as cf, json, os, random, re, shutil, subprocess, sys, time
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter
UP, DOWN, LEFT, RIGHT, START = 82, 81, 80, 79, 30; BUTTONS = [4, 5, 6, 7, 8, 9]; QUIET = 1800       # vblanks, 30 seconds
def script(vblanks, seed=1):
    """The same for every game. Start is never down together with another key (Start + button 4 quits, Start + ABXY resets the console)."""
    r = random.Random(seed); ev = []; t = min(QUIET, vblanks // 3)     # first nothing: all versions go through the same scenes, these are compared
    def tap(k, n): ev.append((t, k, '+')); ev.append((t + n, k, '-'))
    while t < min(6000, vblanks * 3 // 5):            # into the game: Start, A and another choice in a menu
        if r.random() < .5: tap(START, 12); t += r.randint(70, 130)
        if r.random() < .5: tap(r.choice([LEFT, LEFT, UP, DOWN, RIGHT]), 8); t += 40      # questions often stand on NO at first, YES is left of it or above
        tap(4, 12); t += r.randint(70, 130)
    start = t + 1200
    while t < vblanks:                            # play
        if t > start: tap(START, 12); t += 60; tap(4, 12); t += 60; start = t + 1200     # out of a pause, on from a result
        n = r.randint(15, 90); d = r.choice([UP, UP, DOWN, LEFT, RIGHT, None])
        if d: tap(d, n)
        for b in r.sample(BUTTONS, r.choice([1, 1, 2])): tap(b, r.randint(6, n))
        t += n + r.randint(4, 20)
    return ','.join(f'{a}:{k}{s}' for a, k, s in sorted(ev))
def run(a, d, image, how, vblanks, keys):
    shutil.rmtree(d, ignore_errors=True); (d / 'data').mkdir(parents=True); (d / 'shots').mkdir()
    for f in ('dc_boot.bin', 'dc_flash.bin'): shutil.copy(a.bios / f, d / 'data')
    env = dict(os.environ, REICAST_DATA=str(d), PANDORY_TESTKEYS=keys, PANDORY_DUMP=f'{vblanks}:{d}/end', PANDORY_PROFILE='1', PANDORY_PIN='0', SDL_AUDIODRIVER='disk', SDL_DISKAUDIOFILE='/dev/null')
    c = [str(a.arm if how == 'arm' else a.pc), '-config', f'config:image={image}', '-config', 'config:aica.LimitFPS=0']
    if how == 'arm':
        c = ['qemu-arm-static', '-L', f'{a.sdk}/ports/.sysroot', '-E', f'LD_LIBRARY_PATH={a.sdk}/libraries_from_pandoradx'] + c; env.update(PANDORY_NO_GL='1', SDL_VIDEODRIVER='dummy')
    else:
        env.update(PANDORY_WINDOW='1', SDL_VIDEODRIVER='offscreen', PANDORY_SHOT=str(d / 'shots'),
                   PANDORY_SHOT_AT=','.join(map(str, [*range(300, QUIET, 40), *range(QUIET, vblanks + 1, 300)])))
    if how == 'int': c += ['-config', 'config:Dynarec.Enabled=0']
    t0 = time.time(); limit = t0 + (150 if how == 'arm' else 60 + vblanks / 12); res = 'too slow or stuck'
    with open(d / 'log', 'wb') as log:
        p = subprocess.Popen(c, env=env, cwd=d, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
        while time.time() < limit and p.poll() is None:
            if (d / 'end').exists(): res = 'ok'; time.sleep(.5); break
            time.sleep(.3)
        else: res = 'ENDED BY ITSELF' if p.poll() is not None else 'ok' if how == 'arm' else res      # qemu is slow in 3D: as far as it comes; the pictures it still makes count
        if p.poll() is None:
            p.terminate()
            try: p.wait(20)
            except subprocess.TimeoutExpired: p.kill(); p.wait(); res = res if res != 'ok' else 'does not stop'
    if res == 'ok' and p.returncode: res = f'exit code {p.returncode}'
    t = (d / 'log').read_text(errors='replace')
    done = sum(map(float, re.findall(r'profile: speed \d+% ([\d.]+) vblanks', t))) * 2 / 3600       # a line for every two seconds
    made = [float(x) for x in re.findall(r'pictures ([\d.]+) made', t)]; speed = [float(x) / 100 for x in re.findall(r'profile: speed (\d+)%', t)]
    k = max(1, len(made) // 4); f = [m / s if s else 0 for m, s in zip(made[-k:], speed[-k:])]    # the last quarter, pictures for a second of the game
    if re.search(r'crash|SIGSEGV|signal \d+', t, re.I) and res == 'ok': res = 'crash note'
    return dict(res=res, fps=round(sum(f) / max(1, len(f)), 1), secs=round(time.time() - t0), minutes=round(done, 1),
                quiet=len(re.findall(r'^picture \d+', t.split('key: scancode')[0], re.M)))        # pictures from before the first key
def shots(d): return [Image.open(f).convert('RGB').resize((320, 240), Image.BOX) for f in sorted((d / 'shots').glob('*.ppm'))]
def flat(i): return max(b - a for a, b in i.getextrema()) < 12
def grid(x, y): return ImageChops.difference(x, y).convert('L').resize((80, 60), Image.BOX).tobytes()      # 4x4 blocks
def same(x, y): g = grid(x, y); return sum(v < 6 for v in g) / len(g)
def detail(i): g = i.convert('L'); return ImageChops.difference(g, g.filter(ImageFilter.BoxBlur(5))).resize((80, 60), Image.BOX).tobytes()   # letters, edges; no slow shades
def compare(rec, ref):
    """The same scene in both, but its fine detail differs in places that stand still in both: broken letters, missing parts. (percent that differs, rec, ref).
    Soulcalibur with the broken letters of December 2026: 16 to 18, without: 0."""
    da, db = [detail(i) for i in rec], [detail(i) for i in ref]; out = []; near = lambda p, q, n: abs(p - q) <= 3 + max(p, q) // n
    still = lambda l: [None] + [[near(p, q, 5) for p, q in zip(l[i], l[i - 1])] for i in range(1, len(l))]; sa, sb = still(da), still(db)
    light = lambda i: sum(i.resize((1, 1), Image.BOX).convert('L').tobytes()); la, lb = [light(i) for i in rec], [light(i) for i in ref]
    for n in range(1, len(da)):
        best = (0, 0)
        for j in range(1, len(db)):
            if abs(la[n] - lb[j]) > 4: continue          # a fade
            act = [near(p, q, 4) for p, q, s, t in zip(da[n], db[j], sa[n], sb[j]) if s and t and max(p, q) > 8]
            if len(act) >= 250: best = max(best, (sum(act) / len(act), j))
        if best[0] > .4: out.append((100 * (1 - best[0]), n, best[1]))
    return sorted(out, reverse=True)
def sheet(path, rec, ref, pairs, title):
    w, h, c = 160, 120, 10; pick = lambda l: [l[i * len(l) // 20] for i in range(20)] if len(l) >= 20 else l
    s = Image.new('RGB', (w * c, h * 4 + 20 + (260 if pairs else 0))); ImageDraw.Draw(s).text((4, 4), title, fill=(255, 255, 0))
    for r, l in enumerate((pick(rec), pick(ref))):
        for i, m in enumerate(l): s.paste(m.resize((w - 2, h - 2)), (i % c * w, 20 + (r * 2 + i // c) * h))
    for i, (v, n, j) in enumerate(pairs[:2]): s.paste(rec[n], (i * 800, 30 + h * 4)); s.paste(ref[j], (i * 800 + 330, 30 + h * 4))
    s.save(path, quality=80)
def unpack(f, tmp):
    if f.suffix.lower() not in ('.7z', '.zip'): return f
    shutil.rmtree(tmp, ignore_errors=True); subprocess.run(['7z', 'x', '-y', f'-o{tmp}', str(f)], check=True, stdout=subprocess.DEVNULL)
    for e in ('.chd', '.gdi', '.cue'):
        if g := sorted(p for p in tmp.rglob('*') if p.suffix.lower() == e): return g[0]
    raise RuntimeError('no .chd, .gdi or .cue in the archive')
def game(a, f, vblanks, keys):
    name = re.sub(r'[^\w-]+', '_', f.stem)[:60]; w = a.work / name; out = a.work / (name + '.json')
    if out.exists() and not a.again: return json.loads(out.read_text())
    r = dict(name=f.stem, bad=[])
    try:
        image = unpack(f, w / 'disc'); hows = ['pc', 'int'] + (['arm'] if a.arm else [])
        with cf.ThreadPoolExecutor(3) as p: res = dict(zip(hows, p.map(lambda h: run(a, w / h, image, h, vblanks, keys), hows)))
        rec, ref = shots(w / 'pc'), shots(w / 'int'); pairs = compare(rec[:res['pc']['quiet']], ref[:res['int']['quiet']]); r.update(res, differ=round(pairs[2][0], 1) if len(pairs) > 2 else 0, same_scenes=len(pairs))
        for h in hows:
            if res[h]['res'] != 'ok': r['bad'].append(f'{h}: {res[h]["res"]}')
            if h != 'int' and res[h]['fps'] < .4 * res['int']['fps'] - 1: r['bad'].append(f'{h}: {res[h]["fps"]} pictures/s at the end, interpreter {res["int"]["fps"]}')
        for h, l in (('pc', rec), ('int', ref)):
            if not l or all(map(flat, l)): r['bad'].append(h + ': never a picture')
            elif len(l) > 8 and all(map(flat, l[-6:])): r['bad'].append(h + ': empty screen at the end')
            elif len(l) > 8 and all(same(l[-1], i) > .999 for i in l[-6:]): r['bad'].append(h + ': picture stands still at the end')
        if r['differ'] >= 4: r['bad'].append(f'the same scene looks different ({r["differ"]:.0f}%)')
        sheet(a.work / (name + '.jpg'), rec, ref, pairs, f'{f.stem}: {"; ".join(r["bad"]) or "ok"}'.encode('latin-1', 'replace').decode('latin-1'))
        if not r['bad']: shutil.rmtree(w)               # only what this test wrote; logs and pictures of bad ones stay
        else: shutil.rmtree(w / 'disc', ignore_errors=True)
    except Exception as e: r['bad'].append(f'test failed: {e!r}')
    out.write_text(json.dumps(r)); print(('BAD ' if r['bad'] else 'ok  ') + r['name'], '; '.join(r['bad']), flush=True); return r
def main():
    p = argparse.ArgumentParser(); P = lambda s: Path(s).resolve()
    p.add_argument('games', type=P); p.add_argument('work', type=P); p.add_argument('--bios', type=P, required=True); p.add_argument('--pc', type=P, required=True); p.add_argument('--arm', type=P)
    p.add_argument('--sdk', default='/opt/pandorydx'); p.add_argument('--minutes', type=float, default=4); p.add_argument('--jobs', type=int, default=3); p.add_argument('--only', default=''); p.add_argument('--again', action='store_true')
    a = p.parse_args(); a.work.mkdir(parents=True, exist_ok=True); v = int(a.minutes * 3600); keys = script(v)
    l = sorted(f for f in a.games.rglob('*') if f.suffix.lower() in ('.chd', '.gdi', '.cue', '.7z', '.zip') and a.only.lower() in f.name.lower()); l = [f for f in l if not (f.suffix.lower() == '.cue' and f.with_suffix('.gdi').exists())]
    def disc(f):                                  # an archive without a disc in it (BIOS files) is no game
        if f.suffix.lower() not in ('.7z', '.zip'): return True
        return any(e in subprocess.run(['7z', 'l', str(f)], capture_output=True, text=True).stdout.lower() for e in ('.chd', '.gdi', '.cue'))
    l = [f for f in l if disc(f) or print('no game in it, skipped:', f.name)]
    print(len(l), 'games,', a.minutes, 'minutes each', flush=True); t = time.time()
    with cf.ThreadPoolExecutor(a.jobs) as p: r = list(p.map(lambda f: game(a, f, v, keys), l))
    r.sort(key=lambda x: (not x['bad'], -x.get('differ', 0)))
    with open(a.work / 'report.txt', 'w') as o:
        print(f'{len(r)} games, {sum(bool(x["bad"]) for x in r)} to look at, {round((time.time() - t) / 60)} minutes', file=o)
        for x in r: print('BAD' if x['bad'] else 'ok ', x['name'], '|', '; '.join(x['bad']) or '-', '| pictures/s', *(f'{h} {x[h]["fps"]}' for h in ('pc', 'int', 'arm') if h in x), '| qemu played', x['arm']['minutes'] if 'arm' in x else 0, 'min | difference', x.get('differ', '-'), 'in', x.get('same_scenes', '-'), 'scenes', file=o)
    print((a.work / 'report.txt').read_text())
if __name__ == '__main__': main()
