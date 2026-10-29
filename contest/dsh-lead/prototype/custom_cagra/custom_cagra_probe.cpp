// Prototype: custom GPU kNN graph -> CAGRA index via cuvsCagraIndexFromArgs,
// then serialize/deserialize/search with hipVS C API. Uses no internal cuVS C++ headers.
#include <cuvs/core/c_api.h>
#include <cuvs/neighbors/cagra.h>
#include <cuvs/distance/distance.h>
#include <dlpack/dlpack.h>
#include <hip/hip_runtime.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>
#include <algorithm>
#include <string>

#define CHECK_CUVS(call) do { cuvsError_t e=(call); if(e!=CUVS_SUCCESS){fprintf(stderr,"cuvs err %s @ %d: %s\n",#call,__LINE__,cuvsGetLastErrorText());exit(1);} } while(0)
#define CHECK_HIP(call) do { hipError_t e=(call); if(e!=hipSuccess){fprintf(stderr,"hip err %s @ %d: %s\n",#call,__LINE__,hipGetErrorString(e));exit(1);} } while(0)

static void make_tensor(void* ptr, int ndim, int64_t* shape, int code, int bits, DLManagedTensor* t) {
  t->dl_tensor.data = ptr;
  t->dl_tensor.device.device_type = kDLCUDA;
  t->dl_tensor.device.device_id = 0;
  t->dl_tensor.ndim = ndim;
  t->dl_tensor.dtype.code = code;
  t->dl_tensor.dtype.bits = bits;
  t->dl_tensor.dtype.lanes = 1;
  t->dl_tensor.shape = shape;
  t->dl_tensor.strides = nullptr;
  t->dl_tensor.byte_offset = 0;
  t->manager_ctx = nullptr;
  t->deleter = nullptr;
}

// exact kNN for small N: one thread per query, K in registers
template<int K>
__global__ void knn_exact_small(const float* __restrict__ data, int n, int dim, uint32_t* __restrict__ graph) {
  int q = blockIdx.x * blockDim.x + threadIdx.x;
  if (q >= n) return;
  float best[K];
  int idx[K];
  for (int i=0;i<K;++i){best[i]=1e30f; idx[i]=-1;}
  for (int j=0;j<n;++j) {
    float d=0.f;
    for (int t=0;t<dim;++t){float diff=data[q*dim+t]-data[j*dim+t]; d+=diff*diff;}
    if (d < best[K-1]) {
      int pos=K-1;
      while (pos>0 && best[pos-1] > d) { best[pos]=best[pos-1]; idx[pos]=idx[pos-1]; --pos; }
      best[pos]=d; idx[pos]=j;
    }
  }
  for (int i=0;i<K;++i) graph[q*K+i] = idx[i] >= 0 ? (uint32_t)idx[i] : 0u;
}

int main(int argc, char** argv) {
  int n = argc>1 ? atoi(argv[1]) : 1024;
  int dim = argc>2 ? atoi(argv[2]) : 32;
  int k = argc>3 ? atoi(argv[3]) : 16;
  const char* path = argc>4 ? argv[4] : "/tmp/custom_cagra_probe.index";
  if (k != 16 && k != 32 && k != 64) { fprintf(stderr,"K must be 16/32/64\n"); return 2; }

  std::vector<float> hdata((size_t)n*dim);
  srand(42);
  for (auto& x : hdata) x = (float)rand()/RAND_MAX;
  std::vector<float> hq(dim);
  for (auto& x : hq) x = (float)rand()/RAND_MAX;

  float *d_data=nullptr, *d_q=nullptr;
  uint32_t *d_graph=nullptr;
  CHECK_HIP(hipMalloc(&d_data, (size_t)n*dim*sizeof(float)));
  CHECK_HIP(hipMalloc(&d_q, (size_t)dim*sizeof(float)));
  CHECK_HIP(hipMalloc(&d_graph, (size_t)n*k*sizeof(uint32_t)));
  CHECK_HIP(hipMemcpy(d_data, hdata.data(), (size_t)n*dim*sizeof(float), hipMemcpyHostToDevice));
  CHECK_HIP(hipMemcpy(d_q, hq.data(), (size_t)dim*sizeof(float), hipMemcpyHostToDevice));

  int block=128, grid=(n+block-1)/block;
  if (k==16) hipLaunchKernelGGL((knn_exact_small<16>), dim3(grid), dim3(block), 0, 0, d_data, n, dim, d_graph);
  else if (k==32) hipLaunchKernelGGL((knn_exact_small<32>), dim3(grid), dim3(block), 0, 0, d_data, n, dim, d_graph);
  else hipLaunchKernelGGL((knn_exact_small<64>), dim3(grid), dim3(block), 0, 0, d_data, n, dim, d_graph);
  CHECK_HIP(hipDeviceSynchronize());

  cuvsResources_t res;
  CHECK_CUVS(cuvsResourcesCreate(&res));
  int64_t dshape[2]={n,dim}, gshape[2]={n,k};
  DLManagedTensor dt, gt;
  make_tensor(d_data,2,dshape,kDLFloat,32,&dt);
  make_tensor(d_graph,2,gshape,kDLUInt,32,&gt);
  cuvsCagraIndex_t index;
  CHECK_CUVS(cuvsCagraIndexCreate(&index));
  CHECK_CUVS(cuvsCagraIndexFromArgs(res, L2Expanded, &gt, &dt, index));
  int64_t gd=-1, sz=-1;
  CHECK_CUVS(cuvsCagraIndexGetGraphDegree(index,&gd));
  CHECK_CUVS(cuvsCagraIndexGetSize(index,&sz));
  printf("index size=%lld dim=%d graph_degree=%lld\n", (long long)sz, dim, (long long)gd);

  CHECK_CUVS(cuvsCagraSerialize(res, path, index, true));
  CHECK_CUVS(cuvsCagraIndexDestroy(index));
  cuvsCagraIndex_t index2;
  CHECK_CUVS(cuvsCagraIndexCreate(&index2));
  CHECK_CUVS(cuvsCagraDeserialize(res, path, index2));

  int topk=10;
  uint32_t* d_nb=nullptr; float* d_dist=nullptr;
  CHECK_HIP(hipMalloc(&d_nb,(size_t)topk*sizeof(uint32_t)));
  CHECK_HIP(hipMalloc(&d_dist,(size_t)topk*sizeof(float)));
  int64_t qshape[2]={1,dim}, nshape[2]={1,topk}, dshape2[2]={1,topk};
  DLManagedTensor qt, nt, dst;
  make_tensor(d_q,2,qshape,kDLFloat,32,&qt);
  make_tensor(d_nb,2,nshape,kDLUInt,32,&nt);
  make_tensor(d_dist,2,dshape2,kDLFloat,32,&dst);
  cuvsCagraSearchParams_t sp;
  CHECK_CUVS(cuvsCagraSearchParamsCreate(&sp));
  cuvsFilter filter; filter.type=NO_FILTER; filter.addr=(uintptr_t)nullptr;
  CHECK_CUVS(cuvsCagraSearch(res, sp, index2, &qt, &nt, &dst, filter));
  uint32_t h_nb[10]; float h_dist[10];
  CHECK_HIP(hipMemcpy(h_nb,d_nb,sizeof(h_nb),hipMemcpyDeviceToHost));
  CHECK_HIP(hipMemcpy(h_dist,d_dist,sizeof(h_dist),hipMemcpyDeviceToHost));
  printf("neighbors:"); for(int i=0;i<topk;++i) printf(" %u",h_nb[i]); printf("\n");
  printf("distances:"); for(int i=0;i<topk;++i) printf(" %.4f",h_dist[i]); printf("\n");
  printf("OK index=%s\n", path);
  return 0;
}
