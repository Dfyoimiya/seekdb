// Experimental CAGRA graph construction in the answer repository, not a hipVS modification.
// NN-Descent supplies initial neighbors; these kernels validate and add reverse edges.
#include <hip/hip_runtime.h>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
constexpr unsigned kWave = 32;
constexpr unsigned kMaxDegree = 256;

// One wave per row. Every neighbor must be legal, distinct, and non-self.
__global__ void validate_rows(const unsigned* graph, unsigned n, unsigned degree, unsigned* error)
{
  const unsigned row=blockIdx.x, lane=threadIdx.x;
  if (row>=n) return;
  __shared__ unsigned neighbors[kMaxDegree];
  for (unsigned k=lane;k<degree;k+=kWave) neighbors[k]=graph[size_t(row)*degree+k];
  __syncthreads();
  bool bad=false;
  for (unsigned k=lane;k<degree;k+=kWave) {
    unsigned v=neighbors[k];
    if (v>=n || v==row) bad=true;
    for (unsigned j=0;j<k;++j) if (neighbors[j]==v) bad=true;
  }
  if (__ballot(bad) && lane==0) atomicOr(error,1u);
}

// Rank launches share a stream, preserving rank priority without CPU gathers or per-rank copies.
__global__ void reverse_rank(const unsigned* graph,unsigned* reverse,unsigned* counts,
                             unsigned n,unsigned degree,unsigned rank)
{
  const unsigned src=blockIdx.x*blockDim.x+threadIdx.x;
  if (src>=n) return;
  const unsigned dst=graph[size_t(src)*degree+rank];
  if (dst>=n || dst==src) return;
  unsigned slot=atomicAdd(counts+dst,1u);
  if (slot<degree) reverse[size_t(dst)*degree+slot]=src;
}

// Preserve the first half of the initial neighbor list, and insert distinct incoming neighbors.
// The operation is in-place but rows are independent after all reverse-rank launches finish.
__global__ void merge_reverse(unsigned* graph,const unsigned* reverse,const unsigned* counts,
                              unsigned n,unsigned degree)
{
  const unsigned row=blockIdx.x,lane=threadIdx.x;
  if (row>=n) return;
  __shared__ unsigned neighbors[kMaxDegree];
  for (unsigned k=lane;k<degree;k+=kWave) neighbors[k]=graph[size_t(row)*degree+k];
  __syncthreads();
  const unsigned protected_count=degree/2;
  unsigned incoming=counts[row]<degree?counts[row]:degree;
  while (incoming>0) {
    const unsigned value=reverse[size_t(row)*degree+--incoming];
    unsigned pos=degree;
    for (unsigned k=lane;k<degree;k+=kWave) if (neighbors[k]==value && k<pos) pos=k;
    for (unsigned delta=kWave/2;delta;delta/=2) {
      unsigned other=__shfl_down(pos,delta,kWave);
      if (other<pos) pos=other;
    }
    pos=__shfl(pos,0,kWave);
    if (pos<protected_count) continue;
    const unsigned last=pos<degree?pos:degree-1;
    unsigned carry[kMaxDegree/kWave];
    // Read all shifted values before any lane writes; no shared-memory race between waves.
    for (unsigned j=0;j<degree/kWave;++j) {
      unsigned k=lane+j*kWave;
      carry[j]=(k>protected_count && k<=last)?neighbors[k-1]:0;
    }
    __syncthreads();
    for (unsigned j=0;j<degree/kWave;++j) {
      unsigned k=lane+j*kWave;
      if (k>protected_count && k<=last) neighbors[k]=carry[j];
    }
    __syncthreads();
    if (lane==0) neighbors[protected_count]=value;
    __syncthreads();
  }
  for (unsigned k=lane;k<degree;k+=kWave) graph[size_t(row)*degree+k]=neighbors[k];
}
}

extern "C" int codex_gpu_optimize_graph(const unsigned* host_graph,long n_long,long degree_long,
                                         void* stream_handle,unsigned** owned_graph)
{
  if (!owned_graph) return 1;
  *owned_graph=nullptr;
  if (!host_graph || n_long<=degree_long || n_long>std::numeric_limits<unsigned>::max() ||
      degree_long<=0 || degree_long>kMaxDegree || degree_long%kWave!=0 ||
      static_cast<size_t>(n_long)>SIZE_MAX/(static_cast<size_t>(degree_long)*sizeof(unsigned))) return 1;
  const unsigned n=static_cast<unsigned>(n_long),degree=static_cast<unsigned>(degree_long);
  const size_t bytes=size_t(n)*degree*sizeof(unsigned);
  hipStream_t stream=reinterpret_cast<hipStream_t>(stream_handle);
  unsigned *graph=nullptr,*reverse=nullptr,*counts=nullptr,*error=nullptr;
  unsigned error_host=0;
  hipError_t rc=hipSuccess;
#define TRY_HIP(call) do { rc=(call); if (rc!=hipSuccess) goto fail; } while (0)
  TRY_HIP(hipMalloc(reinterpret_cast<void**>(&graph),bytes));
  TRY_HIP(hipMalloc(reinterpret_cast<void**>(&error),sizeof(unsigned)));
  TRY_HIP(hipMemcpyAsync(graph,host_graph,bytes,hipMemcpyHostToDevice,stream));
  TRY_HIP(hipMemsetAsync(error,0,sizeof(unsigned),stream));
  hipLaunchKernelGGL(validate_rows,dim3(n),dim3(kWave),0,stream,graph,n,degree,error);
  TRY_HIP(hipGetLastError());
  TRY_HIP(hipMemcpyAsync(&error_host,error,sizeof(unsigned),hipMemcpyDeviceToHost,stream));
  TRY_HIP(hipStreamSynchronize(stream));
  if (error_host) { std::fprintf(stderr,"[gpu-graph] invalid initial graph\n"); goto fail; }
  TRY_HIP(hipMalloc(reinterpret_cast<void**>(&reverse),bytes));
  TRY_HIP(hipMalloc(reinterpret_cast<void**>(&counts),size_t(n)*sizeof(unsigned)));
  TRY_HIP(hipMemsetAsync(counts,0,size_t(n)*sizeof(unsigned),stream));
  for (unsigned rank=0;rank<degree;++rank) {
    hipLaunchKernelGGL(reverse_rank,dim3((n-1u)/256u+1u),dim3(256),0,stream,graph,reverse,counts,n,degree,rank);
    TRY_HIP(hipGetLastError());
  }
  hipLaunchKernelGGL(merge_reverse,dim3(n),dim3(kWave),0,stream,graph,reverse,counts,n,degree);
  TRY_HIP(hipGetLastError());
  TRY_HIP(hipMemsetAsync(error,0,sizeof(unsigned),stream));
  hipLaunchKernelGGL(validate_rows,dim3(n),dim3(kWave),0,stream,graph,n,degree,error);
  TRY_HIP(hipGetLastError());
  TRY_HIP(hipMemcpyAsync(&error_host,error,sizeof(unsigned),hipMemcpyDeviceToHost,stream));
  TRY_HIP(hipStreamSynchronize(stream));
  if (error_host) { std::fprintf(stderr,"[gpu-graph] invalid merged graph\n"); goto fail; }
  hipFree(reverse);hipFree(counts);hipFree(error);
  *owned_graph=graph;
  return 0;
fail:
  std::fprintf(stderr,"[gpu-graph] failure: %s\n",hipGetErrorString(rc));
  // All referenced buffers must remain alive until this stream stops using them.
  hipStreamSynchronize(stream);
  if (reverse) hipFree(reverse);
  if (counts) hipFree(counts);
  if (error) hipFree(error);
  if (graph) hipFree(graph);
  return 1;
#undef TRY_HIP
}
extern "C" void codex_gpu_graph_free(unsigned* graph) { if (graph) hipFree(graph); }

// Host copy is an independent test observation, not part of the graph build path.
extern "C" int codex_gpu_graph_copy_host(const unsigned* graph,unsigned* host,long n,long degree)
{
  if (!graph || !host || n<=0 || degree<=0) return 1;
  return hipMemcpy(host,graph,size_t(n)*degree*sizeof(unsigned),hipMemcpyDeviceToHost)==hipSuccess?0:1;
}
