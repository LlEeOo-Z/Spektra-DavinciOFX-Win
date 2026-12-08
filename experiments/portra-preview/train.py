from pathlib import Path
import os
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
os.environ.setdefault('CUBLAS_WORKSPACE_CONFIG', ':4096:8')

import numpy as np
import torch
from torch import nn
from data import HERE, SEED, PIVOT, LIMIT


class PrintMLP(nn.Module):
    def __init__(self):
        super().__init__()
        self.layers = nn.Sequential(nn.Linear(9, 48), nn.SiLU(), nn.Linear(48, 48),
                                    nn.SiLU(), nn.Linear(48, 48), nn.SiLU(), nn.Linear(48, 3))

    def forward(self, x, p):
        # Exposure gain before film, plus separate EV for any print balance dependence.
        radiance = x * torch.exp2(p[..., :1])
        chroma = x / (x.sum(-1, keepdim=True) + 1e-7)
        controls = torch.cat((p[..., :1]/2, p[..., 1:]), -1).expand_as(x)
        features = torch.cat((torch.log1p(100*radiance)/5, chroma, controls), -1)
        return self.layers(features)  # linear output, no clamp


def load_model(device):
    model = PrintMLP().to(device)
    model.load_state_dict(torch.load(HERE/'model.pt', map_location=device, weights_only=True))
    return model.eval()


def lookup(volume, x):
    grid = torch.log1p(x/PIVOT) * (2/np.log1p(LIMIT/PIVOT)) - 1
    result = nn.functional.grid_sample(volume, grid.view(1,1,1,-1,3), align_corners=True,
                                       padding_mode='border', mode='bilinear')
    return result.reshape(3,-1).T.contiguous()


def main():
    device = 'cuda' if torch.cuda.is_available() else 'cpu'
    torch.manual_seed(SEED)
    torch.use_deterministic_algorithms(True)
    with np.load(HERE/'train.npz') as data:
        x, p, target = [torch.tensor(data[k], device=device) for k in ('rgb','controls','target')]
    model = PrintMLP().to(device)
    opt = torch.optim.Adam(model.parameters(), lr=.002, fused=(device=='cuda'))
    steps = 14000
    schedule = torch.optim.lr_scheduler.CosineAnnealingLR(opt, steps, eta_min=.00008)
    for step in range(steps):
        frame = torch.randint(len(x), (1536,), device=device)
        pixel = torch.randint(x.shape[1], (1536,), device=device)
        ref = target[frame, pixel]
        residual = model(x[frame,pixel], p[frame]) - ref
        loss = (residual.square() / (.025 + ref.abs())).mean()
        opt.zero_grad(set_to_none=True)
        loss.backward()
        opt.step()
        schedule.step()
        if step % 1000 == 0:
            print(step, loss.item(), flush=True)
    torch.save(model.cpu().state_dict(), HERE/'model.pt')


if __name__ == '__main__':
    main()

