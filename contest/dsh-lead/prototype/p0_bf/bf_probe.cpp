// P0: hipVS brute-force exact kNN speed (self-query) as an upper-bound for custom graph build.
#include <cuvs/core/c_api.h>
#include <cuvs/neighbors/cagra.h>
#include <cuvs/neighbors/brute_force.h>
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
  if(argc<6){fprintf(stderr,"usage: %s data N D K out_graph\n",argv[0]);return 2;}
  const char* ds=argv[1]; int64_t n=atoll(argv[2]),d=atoll(argv[3]),k=atoll(argv[4]); const char* og=argv[5];
  float* h=(float*)malloc((size_t)n*d*4); rd(ds,(size_t)n*d,h);
  float* dd=nullptr; HK(hipMalloc(&dd,(size_t)n*d*4)); HK(hipMemcpy(dd,h,(size_t)n*d*4,hipMemcpyHostToDevice));
  cuvsResources_t res; CK(cuvsResourcesCreate(&res));
  int64_t sh[2]={n,d}; DLManagedTensor dt; mk(dd,2,sh,kDLFloat,32,kDLCUDA,&dt);
  cuvsBruteForceIndex_t bf; CK(cuvsBruteForceIndexCreate(&bf));
  auto t0=std::chrono::high_resolution_clock::now(); CK(cuvsBruteForceBuild(res,&dt,L2Expanded,0.f,bf)); HK(hipDeviceSynchronize()); auto t1=std::chrono::high_resolution_clock::now();
  printf("bf_build_ms=%.1f\n",std::chrono::duration<double,std::milli>(t1-t0).count());
  int64_t tk=k+1;
  int64_t* nb=nullptr; float* dist=nullptr; HK(hipMalloc(&nb,(size_t)n*tk*8)); HK(hipMalloc(&dist,(size_t)n*tk*4));
  int64_t qsh[2]={n,d}, nsh[2]={n,tk}, dsh[2]={n,tk}; DLManagedTensor qt,nt,dt2;
  mk(dd,2,qsh,kDLFloat,32,kDLCUDA,&qt); mk(nb,2,nsh,kDLInt,64,kDLCUDA,&nt); mk(dist,2,dsh,kDLFloat,32,kDLCUDA,&dt2);
  cuvsFilter f; f.type=NO_FILTER; f.addr=(uintptr_t)nullptr;
  auto s0=std::chrono::high_resolution_clock::now(); CK(cuvsBruteForceSearch(res,bf,&qt,&nt,&dt2,f)); HK(hipDeviceSynchronize()); auto s1=std::chrono::high_resolution_clock::now();
  double ms=std::chrono::duration<double,std::milli>(s1-s0).count();
  printf("bf_search_n=%lld dim=%lld k=%lld ms=%.1f\n",(long long)n,(long long)d,(long long)k,ms);
  int64_t* hn=(int64_t*)malloc((size_t)n*tk*8); HK(hipMemcpy(hn,nb,(size_t)n*tk*8,hipMemcpyDeviceToHost));
  uint32_t* graph=(uint32_t*)malloc((size_t)n*k*4);
  for(int64_t i=0;i<n;i++){int c=0; for(int64_t j=0;j<tk && c<k;j++){int64_t v=hn[i*tk+j]; if(v!=(int64_t)i) graph[i*k+c++]=(uint32_t)v;} while(c<k) graph[i*k+c++]=0;}
  FILE* fo=fopen(og,"wb"); if(fo){fwrite(graph,4,(size_t)n*k,fo);fclose(fo);} 
  printf("wrote graph %s\n",og);
  return 0;
}
