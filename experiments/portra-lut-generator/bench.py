from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import time
import json
from statistics import median
import numpy as np
import torch
from offline import HERE, OLD, BANK, Engine, nodes, bake, interpolate, cubic
from runtime import Colorizer, lookup


def timed(fn):
    torch.cuda.synchronize()
    start = time.perf_counter()
    fn()
    torch.cuda.synchronize()
    return 1000*(time.perf_counter()-start)


@torch.inference_mode()
def main():
    bank = torch.from_numpy(np.load(BANK)).cuda()
    generator = Colorizer()
    rng = np.random.default_rng(786)
    host = torch.from_numpy(rng.uniform(0,2,(2160,3840,3)).astype('f'))
    frame = host.cuda()
    controls = np.load(OLD/'holdout.npz')['controls']
    book = {}
    def record(key,fn):
        book.setdefault(key,[]).append(timed(fn))
    # Warm both paths and the CUDA allocator.
    generator.configure((0,0,0))
    lookup(interpolate(bank,(0,0,0)),frame).cpu()
    lookup(cubic(bank,(0,0,0)),frame).cpu()
    generator(frame).cpu()
    inter = None
    for p in controls:
        for mode in rng.permutation(['learned','interp','cubic']):
            def update():
                nonlocal inter
                if mode=='learned':
                    generator.configure(p)
                elif mode=='cubic':
                    inter = cubic(bank,p)
                else:
                    inter = interpolate(bank,p)
            record(mode+'_update',update)
            table = generator.table if mode=='learned' else inter
            record(mode+'_fixed_device',lambda:lookup(table,frame))
            record(mode+'_fixed_host',lambda:lookup(table,host.cuda()).cpu())
    first,last = controls[:2]
    # Full 4K first affected frame, continuously keyed controls; warm GPU RGB input/output.
    for p in np.linspace(first,last,48):
        record('keyed_learned_update_and_4k',lambda:lookup(generator.configure(p),frame))
        record('keyed_interp_update_and_4k',lambda:lookup(interpolate(bank,p),frame))
        record('keyed_cubic_update_and_4k',lambda:lookup(cubic(bank,p),frame))
    del bank,frame
    torch.cuda.empty_cache()
    engine = Engine()
    rgb = nodes()
    def upload_bake(p):
        return torch.from_numpy(bake(engine,rgb,p)).contiguous().cuda()
    upload_bake(controls[0])
    for p in controls:
        record('offline_bake_upload',lambda:upload_bake(p))
    engine.close()
    (HERE/'timings.json').write_text(json.dumps(book,indent=1))
    print({key:round(median(ms),3) for key,ms in book.items()})


if __name__=='__main__':
    main()

