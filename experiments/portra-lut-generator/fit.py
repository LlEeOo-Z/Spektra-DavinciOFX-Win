from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import numpy as np
import torch
from offline import HERE, OLD, BANK, ANCHORS, Engine, bake, nodes, N
from runtime import features, lookup

RANK = 24


def main():
    torch.set_num_threads(6)
    train = np.load(OLD/'train.npz')
    hold = np.load(OLD/'holdout.npz')['controls']
    assert not set(map(tuple,hold)) & set(map(tuple,np.concatenate([train['controls'],ANCHORS])))
    pixels = nodes()
    engine = Engine()
    bank = np.lib.format.open_memmap(BANK,mode='w+',dtype='f',shape=(125,3,N,N,N))
    try:
        for i,p in enumerate(ANCHORS):
            bank[i] = bake(engine,pixels,p)
        np.testing.assert_array_equal(bank[62],np.load(OLD/'lut.npy').transpose(3,0,1,2))
    finally:
        engine.close()
    bank.flush()
    # Dual PCA: diagonalise the 125x125 Gram matrix, then reconstruct 24 spatial modes.
    rows = torch.from_numpy(bank).flatten(1)
    mean = rows.mean(0)
    centered = rows-mean
    vals,vec = torch.linalg.eigh((centered @ centered.T).double())
    vec = vec[:,-RANK:].flip([1]).float()
    basis = vec.T @ centered / np.sqrt(len(rows))
    coords = vec*np.sqrt(len(rows))
    # Estimate coordinates of old sparse labeled frames against this same basis.
    # Weak shrinkage toward the mean stabilizes poorly observed modes.
    sparse = []
    volume = basis.reshape(1,RANK*3,N,N,N)
    for rgb,target in zip(train['rgb'],train['target']):
        rgb = torch.from_numpy(rgb)
        design = lookup(volume,rgb).reshape(-1,RANK,3).transpose(1,2).reshape(-1,RANK).double()
        y = (torch.from_numpy(target)-lookup(mean.view(1,3,N,N,N),rgb)).flatten().double()
        sparse.append(torch.linalg.solve(design.T@design+1e-6*torch.eye(RANK),design.T@y))
    controls = np.concatenate([ANCHORS,train['controls']])
    design = features(torch.tensor(controls,dtype=torch.float64))
    target = torch.cat([coords.double(),torch.stack(sparse)])
    weights = torch.linalg.lstsq(design,target,driver='gelsd').solution.float()
    torch.save(dict(weights=weights,mean=mean,basis=basis),HERE/'generator.pt')
    # Same-label ablation: estimate polynomial weights from the 125 anchors alone.
    w = torch.linalg.solve(design[:125],coords.double()).float()
    torch.save(w,HERE/'cache/anchor_only.pt')
    print('Retained variance',float(vals[-RANK:].sum()/vals.sum()),'model bytes',
          (HERE/'generator.pt').stat().st_size,flush=True)


if __name__=='__main__':
    main()

