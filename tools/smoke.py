#!/usr/bin/env python3
"""smoke.py - play the built game headless: new game, found Rome, end turns, save.

    py tools/smoke.py [GAME_FOLDER]        # default game/; about 20 seconds

Fails on a dispatch miss, an unhandled DOS call, or if no save is written.
Frames land in work/smoke/."""
import os, shutil, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
data = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, 'game')
out = os.path.join(ROOT, 'work', 'smoke')
shutil.rmtree(out, ignore_errors=True)
os.makedirs(out)
enters = ','.join(f'{t}:ENTER' for t in (6000, 12000, 20000, 24000, 28000, 37000, 40000, 43000, 46000, 50000, 54000, 58000))
keys = (f'1000:1,2000:4,3000:1,{enters},'                       # VGA, AdLib, mouse; defaults to the first turn
        '64000:B,67000:ENTER,72000:ENTER,76000:ENTER,80000:SPACE,84000:ENTER,88000:SPACE,92000:ENTER,96000:SPACE,'
        '100000:ALT+300,100100:G+100,103000:DOWN,103500:DOWN,104000:DOWN,104500:DOWN,107000:ENTER,'   # GAME, Save Game
        '113000:ENTER,120000:ENTER,125000:ENTER')
shots = ','.join(f'{t}:work/smoke/{t:06d}.bmp' for t in (10000, 35000, 60000, 74000, 82000, 98000, 122000))
exe = next(p for p in ('build/Release/civ.exe', 'build/civ') if os.path.exists(os.path.join(ROOT, p)))
r = subprocess.run([os.path.join(ROOT, exe), '--data', data, '--save', out, '--headless', '--mute', '--seconds', '128',
                    '--keys', keys, '--shot-at', shots], cwd=ROOT, capture_output=True, timeout=120)
log = (r.stdout + r.stderr).decode('latin1')
bad = [l for l in log.splitlines() if '[miss]' in l or 'unhandled' in l or 'divide by zero' in l]
assert r.returncode == 0, f'exit code {r.returncode}'
assert not bad, bad
assert any(f.upper() == 'CIVIL0.SVE' for f in os.listdir(out)), 'no saved game was written'
print('smoke: ok (new game, city, turns, save)')
