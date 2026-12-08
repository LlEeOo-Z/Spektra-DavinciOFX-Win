"""Offline training and evaluation helpers. The video renderer never imports this module."""
from pathlib import Path
import itertools
import sys
import numpy as np
import torch

HERE = Path(__file__).resolve().parent
OLD = HERE.parent/'portra-preview'
sys.path[:0] = [str(HERE),str(OLD)]
from oracle import Engine
from runtime import N

from grid import AXIS, SCALE, interpolate, cubic

ANCHORS = np.array(list(itertools.product(AXIS,repeat=3)))*SCALE
CACHE = HERE/'cache'
CACHE.mkdir(exist_ok=True)
BANK = CACHE/'anchors.npy'


def nodes():
    axis = .01*np.expm1(np.linspace(0,np.log1p(1600.),N))
    b,g,r = np.meshgrid(axis,axis,axis,indexing='ij')
    return np.stack((r,g,b),-1).astype('f')


def bake(engine, x, p):
    return engine.render(x,p,N*N).reshape(N,N,N,3).transpose(3,0,1,2).copy()
