"""Interleaved wall-clock measurements on identical full-size RGB32F frames."""
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ctypes as C
import json
from time import perf_counter
import numpy as np
import torch
from oracle import BASE, Engine, Image, Result, FLOAT, HERE, ROOT
from train import lookup, load_model


class Stream:
    def __init__(self, engine, x):
        self.lib = engine.lib
        self.handle = engine.handle
        self.lib.spk_replace_frame.argtypes = [C.c_void_p,C.POINTER(Image),C.c_void_p]
        self.lib.spk_replace_frame.restype = C.c_int
        self.image = Image(x.ctypes.data_as(FLOAT), x.shape[1], x.shape[0], 3)
        cfg = dict(BASE, exposure_compensation_ev=0., y_filter_shift=0., m_filter_shift=0.)
        self.session = self.lib.spk_open(self.handle,C.byref(self.image),json.dumps(cfg).encode(),None)
        if not self.session:
            raise RuntimeError(self.lib.spk_last_error(self.handle))

    def run(self):
        if self.lib.spk_replace_frame(self.session,C.byref(self.image),None):
            raise RuntimeError(self.lib.spk_last_error(self.handle))
        res = Result()
        try:
            if self.lib.spk_render_float(self.session,b'full',C.byref(res)):
                raise RuntimeError(self.lib.spk_last_error(self.handle))
            assert not res.cached and (res.width,res.height)==(self.image.width,self.image.height)
            return np.ctypeslib.as_array(res.rgb,shape=(res.height*res.width,3)).copy()
        finally:
            self.lib.spk_float_result_free(C.byref(res))

    def close(self):
        self.lib.spk_session_release(self.session)


@torch.inference_mode()
def main():
    torch.set_num_threads(4)
    model = load_model('cuda')
    param = torch.zeros(3,device='cuda')
    volume = torch.from_numpy(np.load(HERE/'lut.npy')).permute(3,0,1,2)[None].contiguous().cuda()
    engine = Engine()
    rng = np.random.default_rng(506)
    timings = {}
    for w,h in [(1920,1080),(3840,2160)]:
        pixels = np.random.default_rng(506+h).random((h,w,3),dtype='f')
        host = torch.from_numpy(pixels.reshape(-1,3))
        gpu = host.cuda()
        stream = Stream(engine,pixels)
        def mlp(z):
            out = torch.empty_like(z)
            for start in range(0,len(z),262144):
                block = z[start:start+262144]
                out[start:start+len(block)] = model(block,param)
            return out
        def lut(z):
            return lookup(volume,z)
        methods = {'engine_host':stream.run, 'lut_device':lambda:lut(gpu),
                   'mlp_device':lambda:mlp(gpu), 'lut_host':lambda:lut(host.cuda()).cpu(),
                   'mlp_host':lambda:mlp(host.cuda()).cpu()}
        def run(fn):
            torch.cuda.synchronize()
            start = perf_counter()
            result = fn()
            torch.cuda.synchronize()
            elapsed = (perf_counter()-start)*1000
            return elapsed,result
        # Check the timed CUDA implementations against the engine on the same frame.
        _,ref = run(stream.run)
        check = {}
        for name,fn in list(methods.items())[1:]:
            _,value = run(fn)
            delta = value[::1009].cpu().numpy()-ref[::1009]
            check[name] = float(np.max(np.abs(delta)))
            assert np.isfinite(delta).all()
            del value
        del ref
        samples = {k:[] for k in methods}
        for rep in range(9):
            for name in rng.permutation(list(methods)):
                ms,value = run(methods[name])
                samples[name].append(ms)
                del value
        timings[str(h)] = dict(samples_ms=samples, max_error_sample=check,
                               median_ms={k:float(np.median(s)) for k,s in samples.items()})
        print(h,timings[str(h)]['median_ms'],flush=True)
        stream.close()
    engine.close()
    del volume, gpu, model
    torch.cuda.empty_cache()
    # Separate pass to avoid keeping two full Vulkan frame arenas in laptop VRAM.
    original = Engine(ROOT/'build/windows/Release/spektrafilm_engine.dll')
    rng = np.random.default_rng(506)
    for w,h in [(1920,1080),(3840,2160)]:
        pixels = np.random.default_rng(506+h).random((h,w,3),dtype='f')
        stream = Stream(original,pixels)
        stream.run()
        times = []
        for _ in range(9):
            start = perf_counter()
            stream.run()
            times.append((perf_counter()-start)*1000)
        stream.close()
        timings[str(h)]['samples_ms']['original_host'] = times
        timings[str(h)]['median_ms']['original_host'] = float(np.median(times))
    original.close()
    (HERE/'timings.json').write_text(json.dumps(timings,indent=2))


if __name__ == '__main__':
    main()

