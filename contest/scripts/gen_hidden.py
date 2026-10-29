#!/usr/bin/env python3
"""Generate hidden-like 250K x 256 random unit vectors + 4096 queries + exact top-100 GT on the instance.

usage: gen_hidden.py <out_dir> [n] [dim] [nq] [seed]
"""
import os
import sys
import numpy as np

out = sys.argv[1] if len(sys.argv) > 1 else "/workspace/data"
n = int(sys.argv[2]) if len(sys.argv) > 2 else 250000
dim = int(sys.argv[3]) if len(sys.argv) > 3 else 256
nq = int(sys.argv[4]) if len(sys.argv) > 4 else 4096
seed = int(sys.argv[5]) if len(sys.argv) > 5 else 20261028
os.makedirs(out, exist_ok=True)
tag = "hidden%dk" % (n // 1000)
base = np.memmap(os.path.join(out, tag + "_base.f32"), dtype="<f4", mode="w+", shape=(n, dim))
qs = np.empty((nq, dim), dtype=np.float32)
rng = np.random.default_rng(seed)
chunk = 20000
for s in range(0, n, chunk):
    b = rng.standard_normal((min(chunk, n - s), dim), dtype=np.float32)
    b /= np.linalg.norm(b, axis=1, keepdims=True)
    base[s:s + b.shape[0]] = b
base.flush()
qs[:] = rng.standard_normal((nq, dim), dtype=np.float32)
qs /= np.linalg.norm(qs, axis=1, keepdims=True)
qs.tofile(os.path.join(out, tag + "_query.f32"))
gt = np.empty((nq, 100), dtype=np.int32)
bn = (np.asarray(base, dtype=np.float64) ** 2).sum(1)
for s in range(0, nq, 64):
    q = qs[s:s + 64].astype(np.float64)
    qn = (q ** 2).sum(1)[:, None]
    d = qn + bn[None, :] - 2.0 * (q @ np.asarray(base, dtype=np.float64).T)
    idx = np.argpartition(d, 100, axis=1)[:, :100]
    rows = np.arange(idx.shape[0])[:, None]
    gt[s:s + 64] = idx[rows, np.argsort(d[rows, idx], axis=1)].astype(np.int32)
np.save(os.path.join(out, tag + "_gt100.npy"), gt)
print("generated", tag, n, dim, nq)
