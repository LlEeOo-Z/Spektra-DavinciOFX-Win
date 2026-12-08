"""Project the original 125 float LUTs onto the fixed, previously fitted PCA modes."""
from pathlib import Path
import sys
import numpy as np
import torch

HERE = Path(__file__).resolve().parent
PARENT = HERE.parent
sys.path.insert(0,str(PARENT))
from grid import cubic
from runtime import Colorizer


def pack():
    torch.set_num_threads(6)
    state = torch.load(PARENT/'generator.pt',weights_only=True)
    modes, mean = state['basis'], state['mean']
    bank = torch.from_numpy(np.load(PARENT/'cache/anchors.npy',mmap_mode='c')).flatten(1)
    gram = torch.zeros((24,24),dtype=torch.float64)
    rhs = torch.zeros((125,24),dtype=torch.float64)
    for start in range(0,mean.numel(),32768):
        cols = slice(start,start+32768)
        b = modes[:,cols].double()
        gram += b @ b.T
        rhs += (bank[:,cols].double()-mean[cols].double()) @ b.T
    coords = torch.linalg.solve(gram,rhs.T).T.contiguous().float()
    torch.save(dict(mean=mean,basis=modes,coordinates=coords),HERE/'portra24.pt')
    # Interpolating the coefficients must match interpolating the projected anchors.
    # Check all three channel planes, an interior setting and an extrapolated corner.
    cols = np.random.default_rng(435).choice(mean.numel(),2048,replace=False)
    projected = mean[cols] + coords @ modes[:,cols]
    model = Colorizer(device='cpu',method='compressed')
    for p in ((0.,0.,0.),(.4,-.65,.27),(-2.,1.,-1.)):
        actual = model.configure(p).flatten()[cols]
        torch.testing.assert_close(actual,cubic(projected,p).flatten(),rtol=1e-5,atol=2e-6)
    print('125 x 24 float32 coordinates:',coords.nbytes,'bytes; package:',(HERE/'portra24.pt').stat().st_size)


if __name__=='__main__':
    pack()

