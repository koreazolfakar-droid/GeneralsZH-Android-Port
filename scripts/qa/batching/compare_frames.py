#!/usr/bin/env python3
"""Compares the batched renders against the unbatched one (level 0), frame by frame.

Level 1 (consecutive merging, the mode gx_batching.txt enables) must match exactly.
Level 2 (experimental opaque regrouping) is reported, not required: the scene's units
interpenetrate on purpose, and at equal-depth fragments there the draw order decides."""
import sys

def read_ppm(path):
    with open(path, 'rb') as f:
        data = f.read()
    parts = data.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

def main():
    work, frames = sys.argv[1], int(sys.argv[2])
    failed = False
    import os
    if os.path.isdir(f'{work}/outB'):
        for i in range(frames):
            _, _, base = read_ppm(f'{work}/outB/frame{i:02d}.ppm')
            _, _, off = read_ppm(f'{work}/out0/frame{i:02d}.ppm')
            diff = sum(1 for k in range(0, len(base), 3) if base[k:k + 3] != off[k:k + 3])
            failed |= diff != 0
            print(f'baseline vs batching off, frame {i}: differing pixels={diff} {"OK" if diff == 0 else "FAIL"}')
    for level in (1, 2):
        for i in range(frames):
            w, h, ref = read_ppm(f'{work}/out0/frame{i:02d}.ppm')
            _, _, got = read_ppm(f'{work}/out{level}/frame{i:02d}.ppm')
            diff = sum(1 for k in range(0, len(ref), 3) if ref[k:k + 3] != got[k:k + 3])
            maxd = max((abs(a - b) for a, b in zip(ref, got)), default=0)
            # A frame that is one flat colour would hide everything: insist on real content.
            distinct = len({ref[k:k + 3] for k in range(0, len(ref), 3 * 97)})
            ok = diff == 0 and distinct > 20
            if level == 1:
                failed |= not ok
                verdict = 'OK' if ok else 'FAIL'
            else:
                verdict = 'exact' if ok else 'differs (report only)'
            print(f'level {level} frame {i}: differing pixels={diff} of {w * h}, max channel diff={maxd} '
                  f'(reference colours sampled={distinct}) {verdict}')
    print('RESULT:', 'FAIL' if failed else 'PASS (level 1 identical to unbatched' + (', batching off identical to baseline)' if os.path.isdir(f'{work}/outB') else ')'))
    sys.exit(1 if failed else 0)

main()
