"""Parameter-grid baselines for offline comparison or independent rendering."""
import itertools
import numpy as np
import torch

AXIS = np.linspace(-.97,.97,5)
SCALE = np.array([2.,1.,1.])


def bracket(p):
    u = (np.asarray(p)/SCALE-AXIS[0])/(AXIS[1]-AXIS[0])
    lo = np.clip(np.floor(u).astype(int),0,3)
    return lo,u-lo


def interpolate(bank,p):
    lo,t = bracket(p)
    table = torch.zeros_like(torch.as_tensor(bank[0]))
    for offset in itertools.product((0,1),repeat=3):
        i = np.ravel_multi_index(lo+offset,(5,5,5))
        weight = np.prod(np.where(offset,t,1-t))
        table.add_(torch.as_tensor(bank[i]),alpha=float(weight))
    return table.unsqueeze(0)


def cubic_weights(p):
    # Separable four-nearest-node cubic Lagrange interpolation on each axis.
    lo,_ = bracket(p)
    weights = np.zeros((3,5))
    for axis,u in enumerate(np.asarray(p)/SCALE):
        start = min(1,max(0,lo[axis]-1))
        ids = np.arange(start,start+4)
        for i in ids:
            other = ids[ids!=i]
            weights[axis,i] = np.prod((u-AXIS[other])/(AXIS[i]-AXIS[other]))
    return np.einsum('i,j,k->ijk',*weights).astype('f').ravel()


def cubic(bank,p):
    w = cubic_weights(p)
    grid = torch.as_tensor(bank)
    return (torch.tensor(w,device=grid.device) @ grid.flatten(1)).reshape(1,*grid.shape[1:])
