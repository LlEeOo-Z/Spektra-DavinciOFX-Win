"""Offline bake for every actual source frame. Never used by the exporter."""
from pathlib import Path
import itertools
import json
import sys
import av
import numpy as np
import torch

HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent))
from offline import Engine, nodes, bake
from runtime import Colorizer, lookup
from video import MATRIX, rgb_array, linearize, encode
from verify_video import audio_info


@torch.inference_mode()
def verify(source, output):
    torch.set_num_threads(4)
    meta = json.loads(output.with_suffix('.json').read_text())
    start,end = np.array(meta['settings']),np.array(meta['end'])
    model = Colorizer(device='cpu',method='compressed')
    mat = torch.tensor(MATRIX).T.contiguous()
    inv = torch.linalg.inv(mat)
    patches = torch.from_numpy(np.random.default_rng(730).uniform(-12,3,(1024,3)).astype('f')).exp2()
    last,records = {},[]
    nodes_rgb = nodes()
    engine = Engine()
    try:
        with av.open(str(source)) as a, av.open(str(output)) as b:
            src,dst = a.streams.video[0],b.streams.video[0]
            total = src.frames
            assert (src.width,src.height,src.average_rate)==(dst.width,dst.height,dst.average_rate)
            assert all((s.codec_context.color_primaries,s.codec_context.color_trc,s.codec_context.colorspace)==(1,1,1) for s in (src,dst))
            for i,(f,g) in enumerate(itertools.zip_longest(a.decode(video=0),b.decode(video=0))):
                assert f is not None and g is not None and f.pts*f.time_base==g.pts*g.time_base
                p = start+(end-start)*i/(src.frames-1)
                table = torch.from_numpy(bake(engine,nodes_rgb,p))[None]
                model.configure(p)
                def sample(frame):
                    return torch.from_numpy(rgb_array(frame)[4::8,4::8].copy()).float()/65535
                rgb = linearize(sample(f)) @ mat
                def display(z):
                    return encode(z @ inv)*255
                expected = display(lookup(table,rgb))
                predicted = display(model(rgb))
                delivered = sample(g)*255
                residuals = dict(model=predicted-expected,delivery=delivered-expected,
                                 codec=delivered-predicted,
                                 probe=display(model(patches))-display(lookup(table,patches)))
                row = {'frame':i}
                for key,err in residuals.items():
                    err = err.reshape(-1,3)
                    delta = err-last[key] if i else torch.zeros_like(err)
                    row[key] = [float(delta.mean(0).abs().max()),float(np.quantile(delta.abs().amax(1).numpy(),.99)),
                                float(np.quantile(err.abs().amax(1).numpy(),.99))]
                    last[key] = err
                records.append(row)
    finally:
        engine.close()
    assert len(records)==meta['frames']==meta['updates']==total
    h,ts = audio_info(source)
    dest_h,dest_ts = audio_info(output)
    assert h==dest_h and ts==dest_ts
    checks = {}
    for key in last:
        rows = np.array([r[key] for r in records[1:]])
        checks[key] = dict(max_global_step=float(rows[:,0].max()),
                           pairs_over_one=int((rows[:,0]>1).sum()),
                           worst_pair_pixel_p99=float(rows[:,1].max()),
                           worst_frame_index=int(rows[:,1].argmax()+1))
    result = dict(frames=len(records),audio_packets=len(ts),audio_hash=h,pts_match=True,
                  summary=checks,per_frame=records)
    (HERE/'temporal.json').write_text(json.dumps(result,indent=1))
    print(len(records),checks)


if __name__=='__main__':
    verify(HERE/'input.mp4',HERE/'keyed.mp4')

