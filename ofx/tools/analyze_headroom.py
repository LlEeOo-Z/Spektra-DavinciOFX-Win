"""Compare float EXR readbacks with diagnostic taps; standard library only."""
import array
import json
import math
from pathlib import Path
import sys

root = Path(sys.argv[1])
w, h = 3840, 2160
plane = w*h

def read(name):
    a = array.array('f')
    with (root/name).open('rb') as f:
        a.fromfile(f, plane*3)
    if sys.byteorder != 'little':
        a.byteswap()
    return a

def stats(a):
    below = above = bad = 0
    lo, hi = math.inf, -math.inf
    for v in a:
        if not math.isfinite(v):
            bad += 1
            continue
        lo, hi = min(lo, v), max(hi, v)
        below += v < 0
        above += v > 1
    return dict(min=lo, max=hi, below_zero=below, above_one=above, nonfinite=bad,
                rgb_elements=len(a))

# Keep the decoder's native GBRAP float format. This bundled FFmpeg's
# automatic GBRAP32F -> GBR32F conversion quantises/clamps through swscale.
# Reading only the first three planes discards alpha without that conversion.
floating = read('host-float32.gbrapf32')
legacy = read('host-legacy32.gbrapf32')
result = dict(floating=stats(floating), legacy=stats(legacy))
rows = [json.loads(s) for s in (root/'resolve-stages.jsonl').read_text().splitlines()]
tap = [r for r in rows if r['stage'] == 'before_materialise'][-1]
samples = []
for x in range(32, w, 64):
    i = h//2*w+x
    samples.append([floating[2*plane+i], floating[i], floating[plane+i]])
result['tap_sample_max_error'] = max(abs(a-b) for aa, bb in zip(samples, tap['samples']) for a,b in zip(aa,bb))
result['tap_min_max_error'] = max(abs(result['floating'][k]-tap[k]) for k in ['min','max'])
result['in_range_legacy_max_error'] = max(abs(a-b) for a,b in zip(floating,legacy) if 0<=a<=1)
result['clipped_values'] = sum(a!=b for a,b in zip(floating,legacy) if a<0 or a>1)

for label, base in [('float',floating),('legacy',legacy)]:
    path = root/f'host-grade-{label}.gbrapf32'
    if path.exists():
        grade = read(path.name)
        result[f'grade_{label}_max_error'] = max(abs(v-(a*0.25+0.125)) for a,v in zip(base,grade))

(root/'host-numeric-results.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
print(json.dumps(result,indent=2))
assert result['floating']['below_zero'] > 0
assert result['legacy']['below_zero'] == 0
assert result['floating']['nonfinite'] == 0
assert result['tap_sample_max_error'] < 1e-8
assert result['tap_min_max_error'] < 1e-8
# Half an RGB16 code plus one float32 ULP at unity for the shader's multiply,
# integer conversion and the host's normalising division.
assert result['in_range_legacy_max_error'] <= 0.5/65535 + 2**-23
for label in ['float','legacy']:
    if f'grade_{label}_max_error' in result:
        assert result[f'grade_{label}_max_error'] < 6e-8
