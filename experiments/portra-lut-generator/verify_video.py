"""Offline decode-through check. Uses an already baked reference for settings recorded by video.py."""
from pathlib import Path
import argparse
import hashlib
import itertools
import json
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import av
import numpy as np
import torch
from runtime import Colorizer, HERE, lookup
from video import MATRIX, linearize, encode, rgb_array


def audio_info(path):
    digest = hashlib.sha256()
    stamps = []
    with av.open(str(path)) as c:
        for packet in c.demux(c.streams.audio[0]):
            if packet.dts is not None:
                digest.update(bytes(packet))
                stamps.append(packet.pts*packet.time_base)
    return digest.hexdigest(),stamps


@torch.inference_mode()
def verify(src,dst):
    torch.set_num_threads(4)
    meta = json.loads(dst.with_suffix('.json').read_text())
    assert meta['end'] is None
    direct = torch.from_numpy(np.load(HERE/'cache/sample_direct.npy'))
    held = np.load(HERE.parent/'portra-preview/holdout.npz')['controls'][0]
    np.testing.assert_array_equal(meta['settings'],held)
    model = Colorizer(device='cpu',method=meta.get('method','learned'))
    model.configure(meta['settings'])
    mat = torch.tensor(MATRIX).T.contiguous()
    inv = torch.linalg.inv(mat)
    errors = {'model_vs_baked':[], 'decoded_vs_model':[]}
    previous = {}
    count = 0
    with av.open(str(src)) as source, av.open(str(dst)) as result:
        streams = [c.streams.video[0] for c in (source,result)]
        assert all((s.codec_context.colorspace,s.codec_context.color_trc,s.codec_context.color_primaries)==(1,1,1) for s in streams)
        assert streams[0].average_rate==streams[1].average_rate
        for a,b in itertools.zip_longest(source.decode(video=0),result.decode(video=0)):
            assert a is not None and b is not None and (a.width,a.height)==(b.width,b.height)
            assert a.pts*a.time_base==b.pts*b.time_base
            def sample(frame):
                return torch.from_numpy(rgb_array(frame)[4::8,4::8].copy()).float()/65535
            x = linearize(sample(a)) @ mat
            model_code = encode(model(x) @ inv)
            direct_code = encode(lookup(direct,x) @ inv)
            for key,residual in [('model_vs_baked',model_code-direct_code),
                                 ('decoded_vs_model',sample(b)-model_code)]:
                if count:
                    delta = (residual-previous[key])*255
                    errors[key].append([float(delta.mean((0,1)).abs().max()),
                                        float(np.quantile(delta.abs().amax(-1).numpy(),.99))])
                previous[key] = residual
            count+=1
    source_hash,source_pts = audio_info(src)
    out_hash,out_pts = audio_info(dst)
    assert source_hash==out_hash and source_pts==out_pts
    assert count==meta['frames']
    summary = dict(frames=count,frame_pairs=count-1,audio_packets=len(out_pts),
                   audio_sha256=out_hash,pts_match=True)
    for key,rows in errors.items():
        rows = np.array(rows)
        summary[key] = dict(max_mean_step=float(rows[:,0].max()),worst_frame=int(rows[:,0].argmax()+1),
                            pairs_above_one_code=int((rows[:,0]>1).sum()),
                            worst_pair_pixel_p99=float(rows[:,1].max()))
    (HERE/'temporal.json').write_text(json.dumps(summary,indent=2))
    print(summary)


if __name__=='__main__':
    p = argparse.ArgumentParser()
    p.add_argument('source',type=Path)
    p.add_argument('output',type=Path)
    args = p.parse_args()
    verify(args.source,args.output)

