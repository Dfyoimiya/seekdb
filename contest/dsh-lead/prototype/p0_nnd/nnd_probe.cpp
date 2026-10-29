// P0: split stock CAGRA build into NN-descent graph build vs FromArgs + serialize.
#include <cuvs/core/c_api.h>
#include <cuvs/neighbors/cagra.h>
#include <cuvs/neighbors/nn_descent.h>
#include <cuvs/distance/distance.h>
#include <dlpack/dlpack.h>
#include <hip/hip_runtime.h>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <vector>
#define CK(c) do{cuvsError_t e=(c); if(e!=CUVS_SUCCESS){fprintf(stderr,"cuvs %s @%d: %s\n",#c,__LINE__,cuvsGetLastErrorText());exit(1);}}while(0)
#define HK(c) do{hipError_t e=(c); if(e!=hipSuccess){fprintf(stderr,"hip %s @%d: %s\n",#c,__LINE__,hipGetErrorString(e));exit(1);}}while(0)
static void mk(void* p,int nd,int64_t* sh,int code,int bits,DLDeviceType dev,DLManagedTensor* t){t->dl_tensor.data=p;t->dl_tensor.device.device_type=dev;t->dl_tensor.device.device_id=0;t->dl_tensor.ndim=nd;t->dl_tensor.dtype.code=code;t->dl_tensor.dtype.bits=bits;t->dl_tensor.dtype.lanes=1;t->dl_tensor.shape=sh;t->dl_tensor.strides=nullptr;t->dl_tensor.byte_offset=0;t->manager_ctx=nullptr;t->deleter=nullptr;}
static void rd(const char* p,size_t n,float* d){FILE* f=fopen(p,"rb");if(!f){perror(p);exit(1);}if(fread(d,4,n,f)!=n){fprintf(stderr,"short read\n");exit(1);}fclose(f);}
int main(int argc,char** argv){
  if(argc<8){fprintf(stderr,"usage: %s data N D K niter out_index out_graph [query nq out_nb]\n",argv[0]);return 2;}
  const char* ds=argv[1]; int64_t n=atoll(argv[2]),d=atoll(argv[3]),k=atoll(argv[4]),nit=atoll(argv[5]); const char* outp=argv[6]; const char* outgraph=argv[7];
  float* h=(float*)malloc((size_t)n*d*4); rd(ds,(size_t)n*d,h);
  float* dd=nullptr; HK(hipMalloc(&dd,(size_t)n*d*4)); HK(hipMemcpy(dd,h,(size_t)n*d*4,hipMemcpyHostToDevice));
  int64_t ds_sh[2]={n,d}; int64_t g_sh[2]={n,k};
  DLManagedTensor dt; mk(dd,2,ds_sh,kDLFloat,32,kDLCUDA,&dt);
  cuvsResources_t res; CK(cuvsResourcesCreate(&res));
  cuvsNNDescentIndexParams_t np; CK(cuvsNNDescentIndexParamsCreate(&np));
  np->metric=L2Expanded; np->graph_degree=(size_t)k; np->intermediate_graph_degree=(size_t)k; np->max_iterations=(size_t)nit; np->termination_threshold=0.0001f; np->return_distances=false;
  uint32_t* hg=(uint32_t*)malloc((size_t)n*k*4); if(!hg){exit(1);} DLManagedTensor gt; mk(hg,2,g_sh,kDLUInt,32,kDLCPU,&gt);
  cuvsNNDescentIndex_t ni; CK(cuvsNNDescentIndexCreate(&ni));
  HK(hipDeviceSynchronize()); auto t0=std::chrono::high_resolution_clock::now();
  CK(cuvsNNDescentBuild(res,np,&dt,&gt,ni)); HK(hipDeviceSynchronize()); auto t1=std::chrono::high_resolution_clock::now();
  double nnd_ms=std::chrono::duration<double,std::milli>(t1-t0).count();
  printf("nnd_build_ms=%.1f n=%lld d=%lld k=%lld niter=%lld\n",nnd_ms,(long long)n,(long long)d,(long long)k,(long long)nit);
  FILE* f=fopen(outgraph,"wb"); if(f){fwrite(hg,4,(size_t)n*k,f);fclose(f);} 
  cuvsCagraIndex_t ci; CK(cuvsCagraIndexCreate(&ci));
  HK(hipDeviceSynchronize()); auto t2=std::chrono::high_resolution_clock::now();
  CK(cuvsCagraIndexFromArgs(res,L2Expanded,&gt,&dt,ci)); HK(hipDeviceSynchronize()); auto t3=std::chrono::high_resolution_clock::now();
  printf("fromargs_ms=%.1f total_graph_ms=%.1f\n",std::chrono::duration<double,std::milli>(t3-t2).count(),nnd_ms+std::chrono::duration<double,std::milli>(t3-t2).count());
  auto s0=std::chrono::high_resolution_clock::now(); CK(cuvsCagraSerialize(res,outp,ci,true)); auto s1=std::chrono::high_resolution_clock::now();
  printf("serialize_ms=%.1f path=%s\n",std::chrono::duration<double,std::milli>(s1-s0).count(),outp);
  if(argc>=11){
    const char* qf=argv[8]; int64_t nq=atoll(argv[9]); const char* outnb=argv[10];
    float* hq=(float*)malloc((size_t)nq*d*4); rd(qf,(size_t)nq*d,hq);
    float* dq=nullptr; HK(hipMalloc(&dq,(size_t)nq*d*4)); HK(hipMemcpy(dq,hq,(size_t)nq*d*4,hipMemcpyHostToDevice));
    int topk=100; int64_t* nb=nullptr; float* dis=nullptr;
    HK(hipMalloc(&nb,(size_t)nq*topk*8)); HK(hipMalloc(&dis,(size_t)nq*topk*4));
    int64_t qs[2]={nq,d}, ns[2]={nq,topk}, ds2[2]={nq,topk};
    DLManagedTensor qt,nt,dtq; mk(dq,2,qs,kDLFloat,32,kDLCUDA,&qt); mk(nb,2,ns,kDLInt,64,kDLCUDA,&nt); mk(dis,2,ds2,kDLFloat,32,kDLCUDA,&dtq);
    cuvsCagraSearchParams_t sp; CK(cuvsCagraSearchParamsCreate(&sp)); sp->itopk_size=512; sp->search_width=4;
    cuvsFilter fl; fl.type=NO_FILTER; fl.addr=(uintptr_t)nullptr;
    auto q0=std::chrono::high_resolution_clock::now(); CK(cuvsCagraSearch(res,sp,ci,&qt,&nt,&dtq,fl)); HK(hipDeviceSynchronize()); auto q1=std::chrono::high_resolution_clock::now();
    printf("search_ms=%.1f\n",std::chrono::duration<double,std::milli>(q1-q0).count());
    int64_t* hn=(int64_t*)malloc((size_t)nq*topk*8); HK(hipMemcpy(hn,nb,(size_t)nq*topk*8,hipMemcpyDeviceToHost));
    FILE* f=fopen(outnb,"wb"); if(f){fwrite(hn,8,(size_t)nq*topk,f);fclose(f);} 
    printf("wrote %s\n",outnb);
  }
  return 0;
}
