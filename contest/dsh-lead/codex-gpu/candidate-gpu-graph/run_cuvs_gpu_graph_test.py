"""GPU kernel oracle tests; run only in an agreed shared-instance window."""
import ctypes as C,json
from pathlib import Path
import numpy as np

import os
def main():
    lib=C.CDLL(os.environ.get('SEEKDB_CUVS_BRIDGE_LIB',str(Path(__file__).resolve().parents[3]/'tools/hipvs_bridge/libseekdb_cuvs_bridge.so')))
    hip=C.CDLL('/opt/rocm/lib/libamdhip64.so')
    hip.hipMemcpy.argtypes=[C.c_void_p,C.c_void_p,C.c_size_t,C.c_int];hip.hipMemcpy.restype=C.c_int
    lib.seekdb_cuvs_gpu_graph_build.argtypes=[C.c_void_p,C.c_long,C.c_long,C.c_void_p,C.POINTER(C.c_void_p)];lib.seekdb_cuvs_gpu_graph_build.restype=C.c_int
    lib.seekdb_cuvs_gpu_graph_free.argtypes=[C.c_void_p];lib.seekdb_cuvs_gpu_graph_free.restype=None

    def reference(g):
        n,k=g.shape;rev=[[] for _ in range(n)]
        for rank in range(k):
            for src in range(n):
                dst=int(g[src,rank])
                if len(rev[dst])<k:rev[dst].append(src)
        out=[]
        for row in range(n):
            a=list(map(int,g[row]));protected=k//2
            for v in reversed(rev[row]):
                pos=a.index(v) if v in a else k
                if pos<protected:continue
                a.insert(protected,v)
                del a[pos+1 if pos<k else k]
            out.append(a)
        return np.asarray(out,dtype=np.uint32)

    def run(g,expect_fail=False):
        g=np.ascontiguousarray(g,dtype=np.uint32);n,k=g.shape;ptr=C.c_void_p()
        rc=lib.seekdb_cuvs_gpu_graph_build(g.ctypes.data,n,k,None,C.byref(ptr))
        if expect_fail:
            assert rc and not ptr.value,(rc,ptr.value)
            return
        assert rc==0 and ptr.value,(rc,ptr.value)
        try:
            out=np.empty_like(g);assert hip.hipMemcpy(out.ctypes.data,ptr,out.nbytes,2)==0
            assert (out<n).all()
            assert all(len(np.unique(r))==k for r in out)
            assert not np.any(out==np.arange(n,dtype=np.uint32)[:,None])
            assert np.array_equal(out[:,:k//2],g[:,:k//2]),'protected edges changed'
            return out
        finally:lib.seekdb_cuvs_gpu_graph_free(ptr)

    cases=[]
    for n,k in [(64,32),(513,256)]:
        g=(np.arange(n,dtype=np.uint32)[:,None]+np.arange(1,k+1,dtype=np.uint32)[None,:])%n
        actual=run(g);assert np.array_equal(actual,reference(g)),(n,k,'reference mismatch')
        cases.append(f'cyclic_{n}_{k}_exact_rank_merge')
    rng=np.random.default_rng(4516);n,k=127,32
    g=np.asarray([rng.choice(np.delete(np.arange(n),i),k,replace=False) for i in range(n)],np.uint32)
    a=run(g)
    # For collisions with rank truncation, accept any valid incoming ordering, but no invented edge.
    for row in range(n):
        possible=set(map(int,g[row]))|{src for src in range(n) if row in g[src]}
        assert set(map(int,a[row]))<=possible
    cases.append('collision_rank_truncation_graph_properties')
    for name in ['duplicate','range','self']:
        bad=g.copy()
        if name=='duplicate':bad[3,1]=bad[3,0]
        elif name=='range':bad[3,0]=n
        else:bad[3,0]=3
        run(bad,True);cases.append('reject_'+name)
    # A failed input must not poison the following graph or expose a partially constructed pointer.
    run(g);cases.append('success_after_validation_failures')
    print(json.dumps({'status':'PASS','cases':cases,'count':len(cases)},indent=2))

if __name__ == "__main__":
    main()
