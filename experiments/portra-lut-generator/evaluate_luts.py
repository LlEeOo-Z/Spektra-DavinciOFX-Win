from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import itertools
import json
from collections import defaultdict
import numpy as np
import torch
from offline import CACHE, BANK, OLD, HERE, Engine, bake, nodes, interpolate, cubic
from runtime import Colorizer, lookup, features
from evaluate import stats, graded_metrics, grade, Y
from data import samples, GROUPS


def measured(a,b):
    return dict(**stats(a,b),post=graded_metrics(a,b))


@torch.inference_mode()
def main(compressed=False):
    torch.set_num_threads(5)
    model = Colorizer(device='cpu')
    compact = Colorizer(device='cpu',method='compressed') if compressed else None
    bank = np.load(BANK,mmap_mode='c')
    anchor_weights = torch.load(CACHE/'anchor_only.pt',weights_only=True)
    data = np.load(OLD/'holdout.npz')
    shots = np.load(OLD/'shots.npz')
    engine = Engine()
    rng = np.random.default_rng(18041)
    nodes_rgb = nodes()
    inputs = list(zip(data['controls'],data['rgb'],data['target']))
    neutral = samples(rng,2048)
    inputs.append(((0.,0.,0.),neutral,engine.render(neutral,(0.,0.,0.))))
    corner_x = samples(rng,512)
    for p in itertools.product((-2.,2.),(-1.,1.),(-1.,1.)):
        inputs.append((p,corner_x,engine.render(corner_x,p)))
    ramp = np.repeat(np.geomspace(.000001,16,512,dtype='f')[:,None],3,1)
    pools = defaultdict(list)
    by_combo = []
    ramps = []
    for i,(p,x,y) in enumerate(inputs):
        group = 'held' if i<16 else ('neutral' if i==16 else 'corner')
        volume = torch.from_numpy(bake(engine,nodes_rgb,p))[None]
        if i==0 and not compressed:
            np.save(CACHE/'sample_direct.npy',volume.numpy())
        learned = model.configure(p)
        coef = features(torch.as_tensor(p,dtype=torch.float32)) @ anchor_weights
        ablation = torch.addmv(model.state['mean'],model.state['basis'].T,coef).view_as(volume)
        tables = dict(direct=volume,interp=interpolate(bank,p),cubic=cubic(bank,p),learned=learned,anchors_fit=ablation)
        if compact:
            tables['compressed'] = compact.configure(p)
        refs = {'chart':(x,y),'ramp':(ramp,engine.render(ramp,p))}
        if i<16:
            for name in shots.files:
                refs[name]=(shots[name],engine.render(shots[name],p))
        combos = dict(settings=list(map(float,p)),group=group)
        for method,table in tables.items():
            combos[method] = dict(node_gap=stats(table.flatten(2)[0].T.numpy(),volume.flatten(2)[0].T.numpy()))
            for name,(rgb,ref) in refs.items():
                z = torch.from_numpy(rgb)
                a = lookup(table,z).numpy()
                baseline = lookup(volume,z).numpy()
                if name=='ramp':
                    for style in ('lift','shoulder'):
                        da,db = [np.diff(grade(v,style)@Y) for v in (a,ref)]
                        clear = abs(db)>1e-5
                        ramps.append(dict(combo=i,group=group,method=method,style=style,
                                          clear=int(clear.sum()),reverse=int((clear & (da*db<0)).sum()),
                                          flat=int((clear & (abs(da)<.1*abs(db))).sum())))
                    continue
                pools[group,name,method].append((a,ref,baseline))
                if name=='chart':
                    combos[method]['chart']=stats(a,ref)
                    for category,v,t,d in zip(GROUPS,np.split(a,6),np.split(ref,6),np.split(baseline,6)):
                        pools[group,category,method].append((v,t,d))
        by_combo.append(combos)
    engine.close()
    result = {}
    for (group,name,method),rows in pools.items():
        a,b,d = [np.concatenate(v) for v in zip(*rows)]
        result['/'.join((group,name,method))] = dict(engine=measured(a,b),baked=measured(a,d))
    directory = HERE/'compressed' if compressed else HERE
    (directory/'quality.json').write_text(json.dumps(dict(summary=result,combos=by_combo,ramps=ramps),indent=1))


if __name__=='__main__':
    main(compressed='--compressed' in sys.argv)

