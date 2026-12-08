"""Match the original grade, optical reference and candidate looks on the same frames."""
from pathlib import Path
import json
import sys
import av
import numpy as np
import torch
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent))
from offline import Engine, nodes, bake
from runtime import Colorizer, lookup
from video import MATRIX, linearize, encode, rgb_array
from display_look import NaturalLook

SOURCE = HERE.parent/'compressed/input.mp4'
BEFORE = HERE.parent/'compressed/keyed.mp4'
INDICES = [23,81,154,274]
PARAMS = json.loads(BEFORE.with_suffix('.json').read_text())


def selected(path):
    with av.open(str(path)) as c:
        results = {}
        stream = c.streams.video[0]
        for i,f in enumerate(c.decode(video=0)):
            if i in INDICES:
                results[i] = (torch.from_numpy(rgb_array(f)[::4,::4].copy()).float()/65535,
                              f.pts*f.time_base)
            if i==INDICES[-1]:
                break
        return results,stream.frames


def patch_card(rows, headers, path):
    width,height = 315,177
    canvas = Image.new('RGB',(width*len(headers),height*len(rows)+31),'#1c1c1c')
    draw = ImageDraw.Draw(canvas)
    for j,h in enumerate(headers):
        draw.text((j*width+8,9),h,fill='white')
    for i,row in enumerate(rows):
        for j,code in enumerate(row):
            lin = linearize(code.clamp(0,1))
            srgb = torch.where(lin<.0031308,lin*12.92,1.055*lin.pow(1/2.4)-.055)
            panel = Image.fromarray(np.rint(srgb.numpy()*255).astype('uint8')).resize(
                (width,height), Image.Resampling.LANCZOS)
            canvas.paste(panel,(j*width,31+i*height))
    canvas.save(path,quality=94,subsampling=0)


def source_roundtrip(code, pix_fmt):
    f = av.VideoFrame.from_ndarray((code*65535).round().numpy().astype('uint16'),format='rgb48le')
    f = f.reformat(format=pix_fmt,dst_colorspace='ITU709',src_color_range='JPEG',
                   dst_color_range='MPEG')
    return torch.from_numpy(rgb_array(f)).float()/65535


@torch.inference_mode()
def main():
    torch.set_num_threads(4)
    source,n = selected(SOURCE)
    prior,_ = selected(BEFORE)
    start,end = np.array(PARAMS['settings']),np.array(PARAMS['end'])
    mat = torch.tensor(MATRIX).T.contiguous()
    inv = torch.linalg.inv(mat)
    rgb_nodes = nodes()
    engine = Engine()
    model = Colorizer(device='cpu',method='compressed')
    natural = NaturalLook(inv)
    rows, candidates, stats = [],[],[]
    try:
        neutral = torch.from_numpy(bake(engine,rgb_nodes,(0,0,0)))[None]
        # A/B for folding the display transform into the material lattice.
        composed = natural(torch.from_numpy(rgb_nodes) @ inv,neutral[0].movedim(0,-1))
        composed = composed.movedim(-1,0).contiguous()[None]
        for i in INDICES:
            x,pts = source[i]
            y,y_pts = prior[i]
            assert pts==y_pts
            p = start+(end-start)*i/(n-1)
            scene = linearize(x) @ mat
            direct_table = torch.from_numpy(bake(engine,rgb_nodes,p))[None]
            direct = lookup(direct_table,scene) @ inv
            model.configure(p)
            approximation = model(scene) @ inv
            neutral_rgb = lookup(neutral,scene) @ inv
            roundtrip = source_roundtrip(x,'yuv420p')
            roundtrip_10 = source_roundtrip(x,'yuv420p10le')
            corrected = natural(linearize(x), lookup(direct_table,scene))
            natural_neutral = natural(linearize(x), lookup(neutral,scene))
            def p99(a,b):
                return float(torch.quantile((a-b).abs().amax(-1).flatten(),.99))
            rows.append([x,encode(direct),encode(approximation),y,encode(neutral_rgb)])
            candidates.append([x,y,encode(corrected),encode(natural_neutral)])
            stats.append(dict(index=i,pts_s=float(pts),params=p.tolist(),
                              source_to_direct_p99=p99(x,encode(direct)),
                              model_to_direct_p99=p99(encode(approximation),encode(direct)),
                              direct_out_of_709_pct=float(((direct<0)|(direct>1)).any(-1).float().mean()*100),
                              composed_vs_pixel_linear_709_p99=p99(lookup(composed,scene),natural_neutral),
                              bypass_mean_error_rgb=(roundtrip-x).mean((0,1)).tolist(),
                              bypass_10_mean_error_rgb=(roundtrip_10-x).mean((0,1)).tolist(),
                              bypass_code_p99=p99(roundtrip,x)))
    finally:
        engine.close()
    patch_card(rows,['Source BT.709','Optical, same settings','LUT approximation','Previous MP4',
                     'Optical, neutral settings'],HERE/'diagnosis.jpg')
    patch_card(candidates,['Source BT.709','Previous MP4','Natural, same settings',
                           'Natural, neutral settings'],HERE/'candidates.jpg')
    (HERE/'diagnosis.json').write_text(json.dumps(stats,indent=2))


if __name__=='__main__':
    main()

