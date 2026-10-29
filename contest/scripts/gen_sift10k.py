import numpy as np
d = np.fromfile('/workspace/data/sift250k_base.f32', dtype='<f4').reshape(-1, 128)[:10000]
with open('/workspace/data/sift10k.tsv', 'w') as f:
    for i, v in enumerate(d):
        f.write(str(i) + '\t[' + ','.join('%.6f' % float(x) for x in v) + ']\n')
print('sift10k made')