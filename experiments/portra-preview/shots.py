"""Save shuffled RGB samples only; each camera take stays entirely in evaluation."""
from pathlib import Path
import argparse
import av
import numpy as np

TO_2020 = np.array([[.627404,.329283,.043313],[.069097,.919540,.011362],
                    [.016391,.088013,.895595]], dtype='f')


def extract(path, rng):
    rows = []
    with av.open(str(path)) as container:
        stream = container.streams.video[0]
        codec = stream.codec_context
        assert (codec.color_primaries, codec.color_trc, codec.colorspace) == (1,1,1)
        for i, frame in enumerate(container.decode(stream)):
            if i in (4, 16, 28, 40):
                rgb = frame.to_ndarray(format='rgb48le').reshape(-1,3)
                v = rgb[rng.choice(len(rgb), 4096, replace=False)].astype('f')/65535
                linear = np.where(v < .081, v/4.5, ((v+.099)/1.099)**(1/.45))
                rows.append(linear @ TO_2020.T)
            if i == 40:
                break
    assert len(rows) == 4
    return np.concatenate(rows)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('clips', type=Path, nargs=2)
    args = parser.parse_args()
    rng = np.random.default_rng(621)
    np.savez_compressed(Path(__file__).with_name('shots.npz'),
                        **{p.stem: extract(p, rng) for p in args.clips})

