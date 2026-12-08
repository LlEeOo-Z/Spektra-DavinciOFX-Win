"""Decode the delivered exports and check the natural display transform independently."""
import argparse
import itertools
import json
from pathlib import Path
import sys

import av
import numpy as np
import torch

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE),str(HERE.parent)]
from compare import BEFORE, INDICES, SOURCE, PARAMS, patch_card, selected
from display_look import NaturalLook
from runtime import Colorizer, lookup
from verify_video import audio_info
from video import MATRIX, encode, linearize

STABLE = HERE/'portra-natural-v2.mp4'
KEYED = HERE/'portra-natural-keyed-v2.mp4'


def integrity(path, audio):
    with av.open(str(SOURCE)) as input_video, av.open(str(path)) as output_video:
        src = input_video.streams.video[0]
        dst = output_video.streams.video[0]
        assert (dst.width,dst.height,dst.average_rate)==(src.width,src.height,src.average_rate)
        codec = dst.codec_context
        assert (codec.color_primaries,codec.color_trc,codec.colorspace,codec.color_range)==(1,1,1,1)
        assert codec.format.name=='yuv420p10le'
        width,height = dst.width,dst.height
        pts = []
        for a,b in itertools.zip_longest(input_video.decode(video=0),output_video.decode(video=0)):
            assert a is not None and b is not None and a.pts*a.time_base==b.pts*b.time_base
            pts.append(b.pts*b.time_base)
        assert all(b>a for a,b in zip(pts,pts[1:]))
        assert len(pts)==src.frames==dst.frames
    assert audio_info(path)==audio
    return dict(frames=len(pts),audio_packets=len(audio[1]),audio_sha256=audio[0],
                pixel_format='yuv420p10le',colour_tags='BT.709 limited',
                width=width,height=height,pts_match=True)


def p99(x):
    return float(torch.quantile(x.flatten(),.99))


@torch.inference_mode()
def compare(stable_path, keyed_path):
    torch.set_num_threads(5)
    audio = audio_info(SOURCE)
    deliveries = {f.stem:integrity(f,audio) for f in (stable_path,keyed_path)}
    source,n = selected(SOURCE)
    old,_ = selected(BEFORE)
    achieved_stable,_ = selected(stable_path)
    achieved_keyed,_ = selected(keyed_path)
    mat = torch.tensor(MATRIX).T.contiguous()
    inv = torch.linalg.inv(mat)
    natural = NaturalLook(inv)
    cubic = Colorizer(device='cpu',method='cubic')
    compact = Colorizer(device='cpu',method='compressed')
    neutral = cubic.configure((0.,0.,0.))
    start,end = np.array(PARAMS['settings']),np.array(PARAMS['end'])
    rows,results = [],[]
    for i in INDICES:
        x,pts = source[i]
        assert old[i][1]==achieved_stable[i][1]==achieved_keyed[i][1]==pts
        lin = linearize(x)
        scene = lin @ mat
        p = start+(end-start)*i/(n-1)
        prior_table = compact.configure(p)
        def drift(code):
            d = natural.lab(linearize(code))-natural.lab(lin)
            return dict(chroma_drift_p99=p99(d[...,1:].norm(dim=-1)), lightness_change_p99=p99(d[...,0].abs()))
        baked = natural(lin,lookup(neutral,scene))
        stable_code = encode(baked)
        keyed_code = encode(natural(lin,lookup(prior_table,scene)))
        pre = encode(lookup(prior_table,scene) @ inv)
        assert bool(torch.isfinite(baked).all()) and baked.min()>=0 and baked.max()<=1
        rows.append([x,old[i][0],achieved_keyed[i][0],achieved_stable[i][0]])
        results.append(dict(index=i,pts_s=float(pts),old=drift(old[i][0]),
                            new_keyed=drift(achieved_keyed[i][0]),new_stable=drift(achieved_stable[i][0]),
                            old_before_encode=drift(pre),new_keyed_before_encode=drift(keyed_code),
                            new_stable_before_encode=drift(stable_code)))
    # 1,024 fixed colours, identical requested keyframes, isolated from the motion and codec.
    rng = np.random.default_rng(730)
    sample_709 = torch.from_numpy(rng.random((1024,3),dtype=np.float32))
    sample = sample_709 @ mat
    traces = {'old':[], 'natural':[]}
    for p in np.linspace(start,end,n):
        table = compact.configure(p)
        traces['old'].append(encode(lookup(table,sample) @ inv))
        traces['natural'].append(encode(natural(sample_709,lookup(table,sample))))
    motion = {}
    for k,values in traces.items():
        values = torch.stack(values)
        delta = values.diff(dim=0).abs().amax(-1)
        motion[k] = dict(worst_frame_p99_code=float((delta*255).quantile(.99,dim=1).max()),
                         endpoint_change_p99_code=p99((values[-1]-values[0]).abs().amax(-1)*255))
    # Tone continuity in the SDR interval, including the near-black end of the ramp.
    ramp = torch.logspace(-6,0,2048)[:,None].expand(-1,3)
    pure = natural.lab(lookup(neutral,ramp @ mat) @ inv)
    result = natural.lab(natural(ramp,lookup(neutral,ramp @ mat)))
    disagree = ((result[:,0].diff()< -1e-6) & (pure[:,0].diff()>=0)).sum().item()
    patch_card(rows,['Source BT.709','Previous MP4','New MP4, same keyframes',
                     'New MP4, neutral settings'],HERE/'comparison.jpg')
    report = dict(deliveries=deliveries,frame_samples=results,patch_motion=motion,
                  added_neutral_tone_reversals=disagree)
    (HERE/'verification.json').write_text(json.dumps(report,indent=2))
    assert disagree==0, f'{disagree} additional neutral ramp reversals'
    print(deliveries,motion,'added neutral ramp reversals',disagree,flush=True)


if __name__=='__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('stable',type=Path,nargs='?',default=STABLE)
    parser.add_argument('keyed',type=Path,nargs='?',default=KEYED)
    options = parser.parse_args()
    compare(options.stable,options.keyed)

