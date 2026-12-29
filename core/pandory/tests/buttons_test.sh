#!/bin/bash
# Every cabinet button in a running game: key events with the cabinet's scancodes through SDL, checked at the console's pad (what the game reads),
# in the menu and at the way out. PC build (build.sh pc). buttons_test.sh <reicast.elf> <a game> <work folder>. Mutants: MUT="29->27" (sed on nothing:
# see README) are builds with one key changed; they must fail.
E=$(realpath "$1"); G=$(realpath "$2"); W=$3; mkdir -p "$W"; W=$(realpath "$W"); ulimit -c 0
exec python3 -I - "$E" "$G" "$W" <<'P'
import os, re, subprocess, sys, concurrent.futures as cf
exe, game, work = sys.argv[1:]
A,B,C,D,EE,F,I,K,L,M,N,O,P = 4,5,6,7,8,9,12,14,15,16,17,18,19
N1,N2,N5,N6,N9 = 30,31,34,35,38
RIGHT,LEFT,DOWN,UP,HOME,PGUP,END,PGDN = 79,80,81,82,74,75,77,78
btn = dict(C=1,B=2,A=4,START=8,UP=16,DOWN=32,LEFT=64,RIGHT=128,Z=256,Y=512,X=1024,D=2048,LT=0x10000,RT=0x20000)
lay = [['A','B','X','Y','LT','RT'], ['X','Y','LT','A','B','RT'], ['RT','LT','A','B','X','Y']]
T0 = 260                                        # vblanks until the game reads its pads
def run(name, steps, settings='', secs=25, args=None):
    """steps: (vblank, scancode, '+' or '-')"""
    d = f'{work}/{name}'; os.makedirs(d+'/settings', exist_ok=True); os.makedirs(d+'/data', exist_ok=True)
    for f in os.listdir(d+'/settings'): os.remove(f'{d}/settings/{f}')
    open(d+'/settings/default.cfg','w').write(settings)
    env = dict(os.environ, REICAST_DATA=d, PANDORY_WINDOW='1', SDL_VIDEODRIVER='offscreen', SDL_AUDIODRIVER='dummy', PANDORY_TESTPAD='1',
               PANDORY_TESTKEYS=','.join(f'{t}:{k}{s}' for t,k,s in sorted(steps)))
    a = args if args is not None else ['-config', 'config:image='+game]
    try: r = subprocess.run([exe]+a, env=env, cwd=d, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=secs); return r.stdout.decode('latin-1'), r.returncode
    except subprocess.TimeoutExpired as e: return (e.stdout or b'').decode('latin-1'), 'still running'
def tap(t, k, n=12): return [(t,k,'+'),(t+n,k,'-')]
end = lambda t: [(t,N1,'+'),(t+10,D,'+')]       # Start + button 4: the quick way out
pads = lambda out: [(int(p),int(b,16),int(x),int(y)) for p,b,x,y in re.findall(r'^pad (\d): (\w+) (-?\d+) (-?\d+)', out, re.M)]
bad = []; n = 0
def check(ok, what):
    global n; n += 1
    if not ok: bad.append(what); print('FAIL:', what)
def buttons(l):
    keys = [[A,B,C,D,EE,F],[K,L,M,N,O,P]]; st = []; want = []; t = T0
    for p in 0,1:
        for i in range(6): st += tap(t, keys[p][i]); want += [(p, btn[lay[l][i]], 0, 0), (p,0,0,0)]; t += 24
    out, rc = run(f'b{l}', st+end(t+40), f'buttons {l}\n'); return l, pads(out), want, rc
def sticks(s):
    dirs = [[(UP,'UP',0,-1),(DOWN,'DOWN',0,1),(LEFT,'LEFT',-1,0),(RIGHT,'RIGHT',1,0)], [(PGUP,'UP',0,-1),(PGDN,'DOWN',0,1),(HOME,'LEFT',-1,0),(END,'RIGHT',1,0)]]
    st = []; want = []; t = T0
    for p in 0,1:
        for k,b,x,y in dirs[p]: st += tap(t,k); want += [(p, btn[b] if s != 2 else 0, x if s != 1 else 0, y if s != 1 else 0), (p,0,0,0)]; t += 24
    st += [(t,UP,'+'),(t+4,RIGHT,'+'),(t+16,UP,'-'),(t+20,RIGHT,'-')]      # a diagonal
    diag = (0, 16|128 if s != 2 else 0, 1 if s != 1 else 0, -1 if s != 1 else 0)
    out, rc = run(f's{s}', st+end(t+60), f'stick {s}\n'); return s, pads(out), want, diag, rc
def start(_):
    st = tap(T0,N1,2) + tap(T0+40,N2,30); out, rc = run('start', st+end(T0+120)); return pads(out), rc, out
def menus(_):
    # each way in and out: no button reaches the game; then QUIT with the stick and A
    t = T0; st = []
    for keys in ([N1,N2],[N2,N1],[I],[N9],[N5],[N6]):
        for _ in 0,1:                            # open, close
            for j,k in enumerate(keys): st += [(t+j*3,k,'+'),(t+14+j,k,'-')]
            t += 40
    out, rc = run('menu', st + tap(t,A) + end(t+60)); return pads(out), rc, out
def quitmenu(_):
    t = T0; st = tap(t,I); t += 30; st += tap(t,UP,3); t += 12; st += tap(t,A,3); out, rc = run('quit', st); return rc, out
def tolist(_):
    t = T0; st = tap(t,I); t += 30; st += tap(t,UP,3)+tap(t+12,UP,3)+tap(t+24,A,3); out, rc = run('list', st); return rc, out
def p2quit(_): out, rc = run('p2quit', [(T0,N2,'+'),(T0+10,N,'+')]); return rc, out
def listrun(_):
    # the list without games: B leaves; the emulator never gets stuck there
    os.makedirs(work+'/empty', exist_ok=True); os.environ['PANDORY_GAMES'] = work+'/empty'
    out, rc = run('nolist', tap(40,B), args=[]); os.environ.pop('PANDORY_GAMES'); return rc, out
with cf.ThreadPoolExecutor(6) as ex:
    fb = [ex.submit(buttons,l) for l in range(3)]; fs = [ex.submit(sticks,s) for s in range(3)]
    f1, f2, f3, f4, f5 = (ex.submit(f,0) for f in (start,menus,quitmenu,tolist,p2quit))
    for f in fb:
        l, got, want, rc = f.result(); got = [g for g in got if not g[1] & btn['START']]
        for i,w in enumerate(want): check(i < len(got) and got[i] == w, f'layout {l}, step {i}: {got[i] if i < len(got) else "nothing"}, not {w}')
        check(rc == 0, f'layout {l}: Start + button 4 ended with {rc}')
    for f in fs:
        s, got, want, diag, rc = f.result()
        for i,w in enumerate(want): check(i < len(got) and got[i] == w, f'stick {s}, step {i}: {got[i] if i < len(got) else "nothing"}, not {w}')
        check(diag in got, f'stick {s}: no diagonal'); check(rc == 0, f'stick {s}: ended with {rc}')
    got, rc, out = f1.result()
    check(got[:4] == [(0,8,0,0),(0,0,0,0),(1,8,0,0),(1,0,0,0)], f'Start of both players: {got[:6]}'); check(not any(g[1] & btn['Y'] for g in got), 'Start + button 4 pressed Y in the game'); check(rc == 0, f'start: ended with {rc}')
    got, rc, out = f2.result()
    check(got[:2] == [(0,4,0,0),(0,0,0,0)], f'six ways to open and close the menu, then A: the game saw {got[:4]}'); check(rc == 0, f'menu: ended with {rc}')
    check(out.count('menu: open') == 6 and out.count('menu: closed') == 6, f"menu opened {out.count('menu: open')} times, closed {out.count('menu: closed')}, not 6 and 6")
    rc, out = f3.result(); check(rc == 0 and 'end: exit code 0' in out, f'QUIT in the menu ended with {rc}')
    rc, out = f4.result(); check(rc == 3, f'BACK TO THE GAME LIST ended with {rc}, not 3')
    rc, out = f5.result(); check(rc == 0 and 'quit: Start + button 4' in out, f'player 2, Start + button 4: {rc}')
rc, out = listrun(0); check(rc == 0, f'B in an empty list ended with {rc}')
print(f'buttons_test: {n} checks, {len(bad)} wrong'); sys.exit(bool(bad))
P
