"""Cold process and warm 4K timings. Run after the video render and verification finish."""
from pathlib import Path
import json
import random
import subprocess
import sys
from time import perf_counter
HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent))
METHODS = ('learned','cubic','compressed')


def cold(method):
    import torch
    import av
    from runtime import Colorizer
    from video import MATRIX, rgb_array, linearize, encode
    def stamp():
        torch.cuda.synchronize()
        return perf_counter()
    t = perf_counter()
    grader = Colorizer(method=method)
    matrix = torch.tensor(MATRIX,device='cuda').T.contiguous()
    inv = torch.linalg.inv(matrix)
    loaded = stamp()
    with av.open(str(HERE/'input.mp4')) as c:
        f = next(c.decode(video=0))
        ready = stamp()
        grader.configure((-1.4,-.8,.65))
        configured = stamp()
        x = torch.from_numpy(rgb_array(f)).cuda().float()/65535
        output = (encode(grader(linearize(x) @ matrix) @ inv)*65535).round().to(torch.uint16).cpu()
        assert output.shape==(f.height,f.width,3)
        landed = stamp()
        print(json.dumps(dict(load_context_ms=(loaded-t)*1000,first_config_ms=(configured-ready)*1000,
                              in_process_first_rgb_ms=(landed-t)*1000)),flush=True)


def run():
    rng = random.Random(719)
    cold_rows = []
    for rep in range(3):
        for method in rng.sample(METHODS,len(METHODS)):
            start = perf_counter()
            with subprocess.Popen([sys.executable,'-s',__file__,'cold',method],stdout=subprocess.PIPE,text=True) as worker:
                row = worker.stdout.readline()
                elapsed = (perf_counter()-start)*1000
                if worker.wait()!=0:
                    raise RuntimeError(method)
            cold_rows.append(dict(method=method,repeat=rep,launch_first_rgb_ms=elapsed,**json.loads(row)))
    import torch
    import numpy as np
    from runtime import Colorizer
    models = {k:Colorizer(method=k) for k in METHODS}
    host = torch.from_numpy(np.random.default_rng(730).random((2160,3840,3),dtype='f'))
    frame = host.cuda()
    params = np.load(HERE.parents[1]/'portra-preview/holdout.npz')['controls']
    warm = {k:[] for k in METHODS}
    def timed(fn):
        torch.cuda.synchronize()
        t = perf_counter()
        fn()
        torch.cuda.synchronize()
        return (perf_counter()-t)*1000
    for model in models.values():
        model.configure((0,0,0))
        model(host.cuda()).cpu()
    for p in np.concatenate([params,params[::-1].copy()*0.98]):
        for method in rng.sample(METHODS,len(METHODS)):
            model = models[method]
            elapsed = timed(lambda:model.configure(p))
            cached = model.table
            assert model.configure(p) is cached
            device = timed(lambda:model(frame))
            transfer = timed(lambda:model(host.cuda()).cpu())
            warm[method].append(dict(update_ms=elapsed,stable_4k_device_ms=device,stable_4k_host_ms=transfer))
    result = dict(cold=cold_rows,warm=warm,torch=torch.__version__,gpu=torch.cuda.get_device_name())
    (HERE/'timings.json').write_text(json.dumps(result,indent=1))
    for method in METHODS:
        print(method,'launch to RGB ms',[round(v['launch_first_rgb_ms']) for v in cold_rows if v['method']==method],
              'warm update P50/P95',np.percentile([v['update_ms'] for v in warm[method]],[50,95]))


if __name__=='__main__':
    if len(sys.argv)>1 and sys.argv[1]=='cold':
        cold(sys.argv[2])
    else:
        run()

