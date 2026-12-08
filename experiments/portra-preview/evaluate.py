from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
import json
import numpy as np
import torch
from oracle import Engine, HERE
from data import samples, NEUTRAL, GROUPS
from train import load_model, lookup

Y = np.array([.2627,.6780,.0593], dtype='f')


def stats(a, b):
    err = np.abs(a-b).max(-1)
    assert np.isfinite(err).all()
    return dict(mean=float(err.mean()), p95=float(np.quantile(err,.95)),
                p99=float(np.quantile(err,.99)), max=float(err.max()))


def grade(x, mode):
    luma = np.maximum(x @ Y, 0.)[...,None]
    gain = 1/(1+2*luma) if mode=='shoulder' else 1+3*np.exp(-luma/.08)
    return x*gain


def graded_metrics(a, b):
    result = {}
    for key in ('shoulder','lift'):
        pred, ref = grade(a,key), grade(b,key)
        error = pred-ref
        result[key] = dict(**stats(pred,ref), chroma_p99=float(np.quantile(
            np.max(np.abs(error-(error@Y)[...,None]),axis=-1),.99)))
    result['new_rails'] = int(np.count_nonzero(((a<=0)|(a>=1)) & (b>0)&(b<1)))
    result['min_max'] = [float(a.min()),float(a.max()),float(b.min()),float(b.max())]
    return result


@torch.inference_mode()
def main():
    torch.set_num_threads(4)
    model = load_model('cpu')
    tbl = torch.from_numpy(np.load(HERE/'lut.npy')).permute(3,0,1,2)[None].contiguous()
    def predict(x,p):
        return model(torch.as_tensor(x), torch.as_tensor(p,dtype=torch.float32)).numpy()
    def lut(x):
        return lookup(tbl, torch.as_tensor(x)).numpy()
    engine = Engine()
    rng = np.random.default_rng(18041)
    x = samples(rng,2048)
    b = engine.render(x,NEUTRAL)
    results = {}
    for method,a in [('MLP',predict(x,NEUTRAL)),('LUT',lut(x))]:
        results['fixed_'+method] = {g:stats(s,t) for g,s,t in zip(GROUPS,np.split(a,6),np.split(b,6))}
        results['fixed_'+method].update(all_pixels=stats(a,b), grade=graded_metrics(a,b))
    np.testing.assert_array_equal(predict(x,NEUTRAL),predict(x,NEUTRAL))
    with np.load(HERE/'holdout.npz') as val:
        x,p,b = [val[k] for k in ('rgb','controls','target')]
    a = np.stack([predict(s,c) for s,c in zip(x,p)])
    results['unseen'] = dict(all_pixels=stats(a,b), grade=graded_metrics(a,b),
                             by_combo=[dict(params=c.tolist(),**stats(s,t)) for c,s,t in zip(p,a,b)])
    results['unseen'].update({g:stats(s,t) for g,s,t in zip(GROUPS,np.split(a,6,1),np.split(b,6,1))})
    results['unseen_frozen_lut'] = stats(lut(x.reshape(-1,3)).reshape(b.shape),b)
    corners = []
    corner_x = samples(rng,512)
    for ev in (-2.,2.):
        for yellow in (-1.,1.):
            for magenta in (-1.,1.):
                c = (ev,yellow,magenta)
                ref = engine.render(corner_x,c)
                corners.append(dict(params=c,mlp=stats(predict(corner_x,c),ref),
                                    frozen_lut=stats(lut(corner_x),ref)))
    results['corners'] = corners
    gray = np.full((64,3),.18,dtype='f')
    results['middle_gray'] = {k:v[0].tolist() for k,v in [
        ('engine',engine.render(gray,NEUTRAL)),('MLP',predict(gray,NEUTRAL)),('LUT',lut(gray))]}
    with np.load(HERE/'shots.npz') as shots:
        for name,x in shots.items():
            for i,c in enumerate([NEUTRAL,p[0],p[1]]):
                b = engine.render(x,c)
                for method,a in [('MLP',predict(x,c))]+([('LUT',lut(x))] if i==0 else []):
                    results[f'{name}_{i}_{method}'] = dict(**stats(a,b),grade=graded_metrics(a,b))
    # Monotone neutral steps; separate significant lost detail from tiny fp noise.
    ramp = np.repeat(np.geomspace(.000001,16,512,dtype='f')[:,None],3,1)
    for method, a in [('MLP',predict(ramp,NEUTRAL)),('LUT',lut(ramp))]:
        b = engine.render(ramp,NEUTRAL)
        for key in ('lift','shoulder'):
            da,db = [np.diff(grade(z,key)@Y) for z in (a,b)]
            clear = abs(db)>1e-5
            results[f'ramp_{method}_{key}'] = dict(clear=int(clear.sum()),
                flattened=int(np.sum(clear & (abs(da)<.1*abs(db)))),
                reversed=int(np.sum(clear & (da*db<0))))
    x = samples(rng,128)
    for axis,lim in enumerate((1.85,.95,.95)):
        pred,ref=[],[]
        for v in np.linspace(-lim,lim,33):
            c = np.array([.31,.023,-.031],dtype='f')
            c[axis] = v
            pred.append(predict(x,c))
            ref.append(engine.render(x,c))
        diff = lambda z, order: np.diff(np.stack(z),n=order,axis=0)
        results['sweep_'+str(axis)] = dict(first=stats(diff(pred,1),diff(ref,1)),
                                             second=stats(diff(pred,2),diff(ref,2)))
    engine.close()
    (HERE/'quality.json').write_text(json.dumps(results,indent=2))


if __name__ == '__main__':
    main()

