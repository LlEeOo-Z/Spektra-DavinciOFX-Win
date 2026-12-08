"""Independent renderer: only the saved coefficient model, basis and PyTorch are required."""
from pathlib import Path
import math
import torch

HERE = Path(__file__).resolve().parent
N = 65
LOG_RANGE = math.log1p(1600.)


def features(settings):
    x = settings / settings.new_tensor([2.,1.,1.])
    terms = [torch.ones_like(x), x]
    for _ in range(3):
        terms.append(2*x*terms[-1]-terms[-2])
    basis = torch.stack(terms,-1)
    return (basis[...,0,:,None,None]*basis[...,1,None,:,None]*basis[...,2,None,None,:]).flatten(-3)


def lookup(volume, rgb):
    shape = rgb.shape
    grid = torch.log1p(rgb.clamp_min(0)*100.) * (2./LOG_RANGE) - 1.
    out = torch.nn.functional.grid_sample(volume,grid.reshape(1,1,1,-1,3),
                                          align_corners=True,padding_mode='border')
    return out.reshape(volume.shape[1],-1).T.reshape(*shape[:-1],volume.shape[1])


class Colorizer:
    def __init__(self, path=None, device='cuda', method='learned'):
        self.device = device
        self.method = method
        if method=='learned':
            self.state = torch.load(path or HERE/'generator.pt',map_location=device,weights_only=True)
        elif method=='compressed':
            from grid import cubic_weights
            self.weights = cubic_weights
            self.state = torch.load(path or HERE/'compressed/portra24.pt',map_location=device,weights_only=True)
        elif method in ('linear','cubic'):
            import numpy as np
            from grid import interpolate, cubic
            self.blend = cubic if method=='cubic' else interpolate
            self.bank = torch.from_numpy(np.load(path or HERE/'cache/anchors.npy')).to(device)
        else:
            raise ValueError(f'Unknown generator {method}')
        self.key = self.table = None
        self.updates = 0

    @torch.inference_mode()
    def configure(self, settings):
        key = tuple(float(v) for v in settings)
        if len(key)!=3 or not all(-limit<=v<=limit for v,limit in zip(key,(2,1,1))):
            raise ValueError("Expected EV in [-2,2] and Y/M in [-1,1]")
        if key != self.key:
            if self.method in ('learned','compressed'):
                if self.method=='learned':
                    p = torch.tensor(key,device=self.device)
                    coeff = features(p) @ self.state['weights']
                else:
                    w = torch.as_tensor(self.weights(key),device=self.device)
                    coeff = w @ self.state['coordinates']
                self.table = torch.addmv(self.state['mean'],self.state['basis'].T,coeff).view(1,3,N,N,N)
            else:
                self.table = self.blend(self.bank,key)
            self.key = key
            self.updates += 1
        return self.table

    def __call__(self, rgb):
        return lookup(self.table,rgb)

