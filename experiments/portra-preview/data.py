from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
import numpy as np
from oracle import Engine, HERE

SEED = 72143
GROUPS = ('gray', 'skin', 'saturated', 'black', 'white', 'mixed')
LIMIT = 16.
PIVOT = .01
N = 65
NEUTRAL = (0., 0., 0.)


def samples(rng, n):
    def ev(lo, hi):
        return .18 * 2**rng.uniform(lo, hi, (n, 1))
    skin = rng.uniform([.95, .49, .30], [1., .82, .68], (n, 3)) * ev(-3, 3)
    sat = rng.random((n, 3))
    sat[np.arange(n), rng.integers(3, size=n)] *= .005
    x = np.concatenate([np.ones((n, 3))*ev(-14, 6), skin, sat*ev(-4, 6),
                        rng.random((n, 3))*ev(-18, -5), rng.uniform(.2, 1, (n, 3))
                        *rng.uniform(5, LIMIT, (n, 1)), rng.random((n, 3))*ev(-8, 6)])
    x[0] = 0
    x[1] = .18
    return x.astype('f')


def main():
    engine = Engine()
    rng = np.random.default_rng(SEED)
    # Volume order B,G,R with R changing fastest, also convenient for grid_sample.
    axis = PIVOT*np.expm1(np.linspace(0, np.log1p(LIMIT/PIVOT), N))
    b, g, r = np.meshgrid(axis, axis, axis, indexing='ij')
    nodes = np.stack([r,g,b], axis=-1).astype('f')
    table = engine.render(nodes, NEUTRAL, N*N).reshape(nodes.shape)
    np.save(HERE/'lut.npy', table)
    cube = HERE/'portra-shaped.cube'
    np.savetxt(cube, table.reshape(-1,3), fmt='%.9g', comments='',
               header='# Input per channel = log1p(linearRGB/.01)/log1p(1600); red fastest\nLUT_3D_SIZE 65')
    restored = np.loadtxt(cube, skiprows=2, dtype='f').reshape(table.shape)
    np.testing.assert_array_equal(restored, table)
    print('LUT baked', flush=True)
    probe = samples(rng, 128)
    perm = rng.permutation(len(probe))
    ref = engine.render(probe, NEUTRAL)
    shuffled = engine.render(probe[perm], NEUTRAL)
    np.testing.assert_allclose(ref[perm], shuffled, rtol=0., atol=2e-6)
    np.testing.assert_array_equal(ref, engine.render(probe, NEUTRAL))
    for name, count, n in [('train', 128, 512), ('holdout', 16, 512)]:
        controls = rng.uniform([-2, -1, -1], [2, 1, 1], (count, 3)).astype('f')
        if name == 'train':
            controls[0] = NEUTRAL
        xs, ys = [], []
        for p in controls:
            x = samples(rng, n)
            xs.append(x)
            ys.append(engine.render(x, p))
        assert np.isfinite(ys).all()
        np.savez_compressed(HERE/f'{name}.npz', rgb=xs, target=ys, controls=controls)
        print(name, len(ys)*len(x), flush=True)
    engine.close()


if __name__ == '__main__':
    main()

