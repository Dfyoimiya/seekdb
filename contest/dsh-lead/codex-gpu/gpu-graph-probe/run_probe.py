"""Isolated fixed-hipVS precision probe; this is not an official SQL benchmark."""
import argparse, ctypes as C, json, os, time, resource
from pathlib import Path
import numpy as np

def bind(path):
    lib=C.CDLL(str(path))
    lib.seekdb_cuvs_build.argtypes=[C.c_void_p,C.c_long,C.c_long];lib.seekdb_cuvs_build.restype=C.c_void_p
    lib.seekdb_cuvs_search.argtypes=[C.c_void_p,C.c_void_p,C.c_long,C.c_long,C.c_void_p,C.c_void_p];lib.seekdb_cuvs_search.restype=C.c_int
    lib.seekdb_cuvs_serialize.argtypes=[C.c_void_p,C.c_char_p];lib.seekdb_cuvs_serialize.restype=C.c_int
    lib.seekdb_cuvs_deserialize.argtypes=[C.c_char_p,C.c_long,C.c_long];lib.seekdb_cuvs_deserialize.restype=C.c_void_p
    lib.seekdb_cuvs_free.argtypes=[C.c_void_p];lib.seekdb_cuvs_free.restype=None
    return lib

def queries(lib,h,q,k):
    ids=np.empty((len(q),k),np.uint32);dist=np.empty((len(q),k),np.float32)
    start=time.perf_counter()
    for j in range(len(q)):
        rc=lib.seekdb_cuvs_search(h,q[j].ctypes.data,1,k,ids[j].ctypes.data,dist[j].ctypes.data)
        if rc: raise RuntimeError(f'GPU search returned {rc}')
    elapsed=time.perf_counter()-start
    assert np.isfinite(dist).all(), 'nonfinite distances'
    assert all(len(np.unique(row))==k for row in ids),'duplicate output ID'
    return ids,dist,elapsed

def recall(ids,gt):
    return float(np.mean([len(set(map(int,a)) & set(map(int,b[:len(a)])))/len(a) for a,b in zip(ids,gt)]))

p=argparse.ArgumentParser();p.add_argument('--precision',choices=['fp16','fp32','mixed','profile','singlecta','nndonly','gpumerge'],required=True);p.add_argument('--dataset',choices=['hidden','sift'],required=True);p.add_argument('--n',type=int,default=10000);p.add_argument('--nq',type=int,default=32);p.add_argument('--repeat',type=int,default=1);a=p.parse_args()
root=Path(__file__).resolve().parent
prefix='hidden250k' if a.dataset=='hidden' else 'sift250k';dim=256 if a.dataset=='hidden' else 128
base=np.fromfile('/workspace/data/'+prefix+'_base.f32',np.float32,count=a.n*dim).reshape(a.n,dim)
q=np.fromfile('/workspace/data/'+prefix+'_query.f32',np.float32,count=a.nq*dim).reshape(a.nq,dim)
assert np.isfinite(base).all() and np.isfinite(q).all()
if a.n==250000:
    gt=np.load('/workspace/data/'+prefix+'_gt100.npy')[:a.nq]
else:
    d=(base*base).sum(1)[None,:]+(q*q).sum(1)[:,None]-2*q@base.T
    gt=np.argsort(d,axis=1)[:,:100]
lib=bind(root/('libprobe_'+a.precision+'.so'))
for rep in range(a.repeat):
    out={'kind':'standalone_single_query_GPU_microbenchmark_not_official_SQL','precision':a.precision,'dataset':a.dataset,'n':a.n,'nq':a.nq,'repeat':rep,'omp':os.getenv('OMP_NUM_THREADS')}
    h=None;h2=None
    try:
        cpu0=resource.getrusage(resource.RUSAGE_SELF);ts=time.perf_counter();h=lib.seekdb_cuvs_build(base.ctypes.data,a.n,dim);out['build_sync_seconds']=time.perf_counter()-ts;cpu1=resource.getrusage(resource.RUSAGE_SELF);out['build_cpu_seconds']=(cpu1.ru_utime+cpu1.ru_stime)-(cpu0.ru_utime+cpu0.ru_stime)
        if not h: raise RuntimeError('GPU build returned null')
        before={}
        for k in (10,100):
            ids,dist,t=queries(lib,h,q,k)
            assert (ids<a.n).all(),'invalid ID'
            before[k]=(ids,dist)
            out['recall'+str(k)]=recall(ids,gt);out['qps'+str(k)]=a.nq/t
        snap=root/f'probe_{a.dataset}_{a.precision}_{a.n}_{rep}.bin'
        ts=time.perf_counter();rc=lib.seekdb_cuvs_serialize(h,os.fsencode(snap));out['snapshot_seconds']=time.perf_counter()-ts
        if rc: raise RuntimeError(f'full snapshot serialize returned {rc}')
        out['snapshot_bytes']=snap.stat().st_size
        lib.seekdb_cuvs_free(h);h=None
        ts=time.perf_counter();h2=lib.seekdb_cuvs_deserialize(os.fsencode(snap),a.n,dim);out['reload_seconds']=time.perf_counter()-ts
        if not h2: raise RuntimeError('snapshot direct reload returned null')
        for k in (10,100):
            ids,dist,_=queries(lib,h2,q[:8],k)
            assert np.array_equal(ids,before[k][0][:8]),'reload changed IDs'
            assert np.allclose(dist,before[k][1][:8],rtol=1e-6,atol=1e-6),'reload changed distances'
        out['roundtrip_exact_first8_both_topk']=True
        out['status']='PASS'
        snap.unlink()
    except Exception as ex:
        out['status']='FAIL';out['error']=str(ex)
        raise
    finally:
        if h: lib.seekdb_cuvs_free(h)
        if h2: lib.seekdb_cuvs_free(h2)
        print(json.dumps(out),flush=True)
