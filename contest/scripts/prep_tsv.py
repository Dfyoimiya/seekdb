#!/usr/bin/env python3
"""Convert a raw float32 vector file into a TSV suitable for `LOAD DATA LOCAL INFILE`.

usage: prep_tsv.py <f32 file> <n> <dim> <out.tsv> [id_start]
Each line: <id>\t[<v0>,<v1>,...]
"""
import sys
import numpy as np

path, n, dim, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
id_start = int(sys.argv[5]) if len(sys.argv) > 5 else 0
data = np.memmap(path, dtype="<f4", mode="r", shape=(n, dim))
with open(out, "w", buffering=1024 * 1024) as f:
    for i in range(n):
        vec = ",".join("%.6f" % float(x) for x in data[i])
        f.write("%d\t[%s]\n" % (i + id_start, vec))
print("wrote", out, n, "rows dim", dim)
