// Build/benchmark stock CAGRA with configurable build_algo/degree/niter on raw f32 files.
#include <cuvs/core/c_api.h>
#include <cuvs/neighbors/cagra.h>
#include <cuvs/distance/distance.h>
#include <dlpack/dlpack.h>
#include <hip/hip_runtime.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <vector>
#include <string>

#define CHECK_CUVS(call) do { cuvsError_t e=(call); if(e!=CUVS_SUCCESS){fprintf(stderr,"cuvs err %s @ %d: %s\n",#call,__LINE__,cuvsGetLastErrorText());exit(1);} } while(0)
#define CHECK_HIP(call) do { hipError_t e=(call); if(e!=hipSuccess){fprintf(stderr,"hip err %s @ %d: %s\n",#call,__LINE__,hipGetErrorString(e));exit(1);} } while(0)

static void make_tensor(void* ptr, int ndim, int64_t* shape, int code, int bits, DLDeviceType dev, DLManagedTensor* t) {
  t->dl_tensor.data=ptr; t->dl_tensor.device.device_type=dev; t->dl_tensor.device.device_id=0;
  t->dl_tensor.ndim=ndim; t->dl_tensor.dtype.code=code; t->dl_tensor.dtype.bits=bits; t->dl_tensor.dtype.lanes=1;
  t->dl_tensor.shape=shape; t->dl_tensor.strides=nullptr; t->dl_tensor.byte_offset=0; t->manager_ctx=nullptr; t->deleter=nullptr;
}
static void read_f32(const char* path, size_t count, float* dst) {
  FILE* f=fopen(path,"rb"); if(!f){perror(path);exit(1);} size_t got=fread(dst,sizeof(float),count,f); if(got!=count){fprintf(stderr,"short read %s: %zu/%zu\n",path,got,count);exit(1);} fclose(f);
}

int main(int argc, char** argv) {
  if (argc < 11) { fprintf(stderr,"usage: %s dataset N D query nq out.nb algo gd igd niter [cpu|dev]\n",argv[0]); return 2; }
  const char* ds=argv[1]; int64_t n=atoll(argv[2]); int64_t d=atoll(argv[3]);
  const char* qf=argv[4]; int64_t nq=atoll(argv[5]); const char* out=argv[6];
  int algo=atoi(argv[7]); int64_t gd=atoll(argv[8]); int64_t igd=atoll(argv[9]); int64_t niter=atoll(argv[10]);
  bool use_cpu = argc > 11 && strcmp(argv[11], "cpu") == 0;

  float *hds=(float*)malloc((size_t)n*d*sizeof(float)); if(!hds){exit(1);} read_f32(ds,(size_t)n*d,hds);
  float *hq=(float*)malloc((size_t)nq*d*sizeof(float)); if(!hq){exit(1);} read_f32(qf,(size_t)nq*d,hq);
  float *dds=nullptr,*dq=nullptr; CHECK_HIP(hipMalloc(&dds,(size_t)n*d*sizeof(float))); CHECK_HIP(hipMalloc(&dq,(size_t)nq*d*sizeof(float)));
  CHECK_HIP(hipMemcpy(dds,hds,(size_t)n*d*sizeof(float),hipMemcpyHostToDevice)); CHECK_HIP(hipMemcpy(dq,hq,(size_t)nq*d*sizeof(float),hipMemcpyHostToDevice));

  cuvsResources_t res; CHECK_CUVS(cuvsResourcesCreate(&res));
  cuvsCagraIndexParams_t ip; CHECK_CUVS(cuvsCagraIndexParamsCreate(&ip));
  ip->build_algo = (enum cuvsCagraGraphBuildAlgo)algo;
  ip->graph_degree = (size_t)gd; ip->intermediate_graph_degree=(size_t)igd; ip->nn_descent_niter=(size_t)niter;
  int64_t dshape[2]={n,d}; DLManagedTensor dt;
  if (use_cpu) { make_tensor(hds,2,dshape,kDLFloat,32,kDLCPU,&dt); } else { make_tensor(dds,2,dshape,kDLFloat,32,kDLCUDA,&dt); }
  cuvsCagraIndex_t idx; CHECK_CUVS(cuvsCagraIndexCreate(&idx));
  CHECK_HIP(hipDeviceSynchronize());
  auto t0=std::chrono::high_resolution_clock::now();
  CHECK_CUVS(cuvsCagraBuild(res, ip, &dt, idx));
  CHECK_HIP(hipDeviceSynchronize());
  auto t1=std::chrono::high_resolution_clock::now();
  double build_ms=std::chrono::duration<double,std::milli>(t1-t0).count();
  int64_t gdout=-1, sizeout=-1; CHECK_CUVS(cuvsCagraIndexGetGraphDegree(idx,&gdout)); CHECK_CUVS(cuvsCagraIndexGetSize(idx,&sizeout));
  printf("mode=%s algo=%d gd=%lld igd=%lld niter=%lld size=%lld graph_degree=%lld build_ms=%.1f\n",
         use_cpu?"cpu":"dev", algo,(long long)gd,(long long)igd,(long long)niter,(long long)sizeout,(long long)gdout,build_ms);

  // search top-100
  int topk=100;
  uint32_t* dnb=nullptr; float* ddist=nullptr; CHECK_HIP(hipMalloc(&dnb,(size_t)nq*topk*sizeof(uint32_t))); CHECK_HIP(hipMalloc(&ddist,(size_t)nq*topk*sizeof(float)));
  int64_t qshape[2]={nq,d}, nshape[2]={nq,topk}, dshape2[2]={nq,topk};
  DLManagedTensor qt,nt,dt2; make_tensor(dq,2,qshape,kDLFloat,32,kDLCUDA,&qt); make_tensor(dnb,2,nshape,kDLUInt,32,kDLCUDA,&nt); make_tensor(ddist,2,dshape2,kDLFloat,32,kDLCUDA,&dt2);
  cuvsCagraSearchParams_t sp; CHECK_CUVS(cuvsCagraSearchParamsCreate(&sp));
  sp->itopk_size = 512; sp->search_width = 4;
  cuvsFilter filter; filter.type=NO_FILTER; filter.addr=(uintptr_t)nullptr;
  CHECK_HIP(hipDeviceSynchronize()); auto s0=std::chrono::high_resolution_clock::now();
  CHECK_CUVS(cuvsCagraSearch(res,sp,idx,&qt,&nt,&dt2,filter)); CHECK_HIP(hipDeviceSynchronize());
  auto s1=std::chrono::high_resolution_clock::now();
  printf("search_nq=%lld topk=%d ms=%.1f qps=%.1f\n",(long long)nq,topk,std::chrono::duration<double,std::milli>(s1-s0).count(), nq/(std::chrono::duration<double>(s1-s0).count()));
  std::vector<uint32_t> hnb((size_t)nq*topk); CHECK_HIP(hipMemcpy(hnb.data(),dnb,hnb.size()*sizeof(uint32_t),hipMemcpyDeviceToHost));
  FILE* f=fopen(out,"wb"); if(!f){perror(out);exit(1);} fwrite(hnb.data(),sizeof(uint32_t),hnb.size(),f); fclose(f);
  printf("wrote %s\n",out);
  return 0;
}
