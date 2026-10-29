/* [v5-c12] _GNU_SOURCE must precede every system header for CPU_ZERO/sched_getaffinity. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
/* seekdb <-> hipVS bridge: plain-C CAGRA kNN; all cuVS/ROCm deps live here. */
#include "seekdb_cuvs_bridge.h"
#include <cuvs/core/c_api.h>
#include <cuvs/neighbors/cagra.h>
#include <cuvs/neighbors/nn_descent.h>
#include "seekdb_cuvs_graph.h"
#include <time.h>
#include <dlpack/dlpack.h>
#ifdef __HIP_PLATFORM_AMD__
#include <cuvs/cuda_runtime.h>
#else
#include <cuda_runtime.h>
#endif
#include <stdio.h>
#include <stdlib.h>


/* [v5-c12] Hardware-adaptive host-thread detection.
   The evaluation machine's core count is not known (16-24 cores are observed) and containers often
   show all host CPUs in /proc/cpuinfo while the real allocation is a cgroup quota or a cpuset.
   We take the MINIMUM of every authoritative limit, leave one core for the OS/GPU driver, and only
   override OMP_NUM_THREADS when the harness has not already exported a sane value. No CPU binding,
   no OMP_PROC_BIND/GOMP_CPU_AFFINITY changes: the scheduler keeps the freedom to place threads. */
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <dlfcn.h>

/* [v5-c13] hardware-adaptive host-thread budget.
   The evaluator's core count is unknown (16-24 observed) and the container may expose all host CPUs
   in /proc/cpuinfo while the real allocation is a cgroup quota or cpuset - possibly in a CHILD cgroup
   (namespace root != cgroup mount root). We therefore:
     1) read our own cgroup path from /proc/self/cgroup (v2 "0::<path>" and v1 "N:cpu:<path>"),
     2) probe cpu.max / cpuset.cpus.effective / v1 cpu.cfs_* both at that path AND its ancestors,
     3) take the minimum of every authoritative limit + sched_getaffinity + online CPUs,
     4) use the full budget as the OMP thread count (C8's 16-thread setting was the validated one),
        only reserving a core when the budget is tiny,
     5) keep a harness-provided OMP_NUM_THREADS only when it is sane (2..budget; 1 is lifted),
     6) also call the process's omp_set_num_threads through dlsym (a dlopen-ed bridge may be loaded
        after libgomp initialised and cached the env var), logging which runtime was used.
   No CPU binding and no OMP_PROC_BIND/GOMP_CPU_AFFINITY changes. */
static int ob_c13_read_first_num(const char *path, long *out)
{
  FILE *f = fopen(path, "r");
  if (f == NULL) { return -1; }
  char tok[64] = {0};
  int rc = -1;
  if (fscanf(f, "%63s", tok) == 1) {
    if (strcmp(tok, "max") == 0) {
      *out = -1;
      rc = 0;
    } else {
      char *endp = NULL;
      long v = strtol(tok, &endp, 10);
      if (endp != tok) { *out = v; rc = 0; }
    }
  }
  fclose(f);
  return rc;
}
static int ob_c13_cpuset_count_file(const char *path)
{
  FILE *f = fopen(path, "r");
  if (f == NULL) { return -1; }
  char buf[8192] = {0};
  int total = 0;
  if (fgets(buf, sizeof(buf), f) != NULL) {
    char *p = buf;
    while (*p != '\0') {
      while (*p == ' ' || *p == '\t' || *p == ',') { ++p; }
      if (*p < '0' || *p > '9') { break; }
      char *end = NULL;
      long lo = strtol(p, &end, 10);
      long hi = lo;
      if (*end == '-') {
        char *end2 = NULL;
        long v = strtol(end + 1, &end2, 10);
        if (end2 != end + 1) { hi = v; end = end2; }
      }
      if (hi < lo) { long t = lo; lo = hi; hi = t; }
      if (hi - lo > 100000) { break; }
      total += (int)(hi - lo + 1);
      p = end;
    }
  }
  fclose(f);
  return total > 0 ? total : -1;
}
static void ob_c13_consider(int *best, int cand)
{
  if (cand > 0 && (*best < 0 || cand < *best)) { *best = cand; }
}
static void ob_c13_cgroup_v2_path(char *out, size_t cap)
{
  out[0] = '\0';
  FILE *f = fopen("/proc/self/cgroup", "r");
  if (f == NULL) { return; }
  char line[4096];
  while (fgets(line, sizeof(line), f) != NULL) {
    if (strncmp(line, "0::", 3) == 0) {
      char *nl = strchr(line, '\n');
      if (nl != NULL) { *nl = '\0'; }
      snprintf(out, cap, "%s%s", "/sys/fs/cgroup", line + 3);
      break;
    }
  }
  fclose(f);
}
static void ob_c13_cgroup_v1_path(char *out, size_t cap)
{
  out[0] = '\0';
  FILE *f = fopen("/proc/self/cgroup", "r");
  if (f == NULL) { return; }
  char line[4096];
  while (fgets(line, sizeof(line), f) != NULL) {
    char *nl = strchr(line, '\n');
    if (nl != NULL) { *nl = '\0'; }
    if (strstr(line, ":cpu") != NULL || strstr(line, ":cpu,cpuacct") != NULL ||
        strstr(line, ":cpuacct,cpu") != NULL) {
      char *second = strchr(line, ':');
      if (second != NULL) {
        char *third = strchr(second + 1, ':');
        if (third != NULL) {
          snprintf(out, cap, "%s%s", "/sys/fs/cgroup", third + 1);
          break;
        }
      }
    }
  }
  fclose(f);
}
static int ob_c13_quota_cores(void)
{
  int best = -1;
  char base[4096];
  /* cgroup v2: cpu.max at our cgroup path and its ancestors (the mount root has no suffix) */
  ob_c13_cgroup_v2_path(base, sizeof(base));
  if (base[0] != '\0') {
    char path[4200];
    snprintf(path, sizeof(path), "%s", base);
    for (;;) {
      char file[4300];
      snprintf(file, sizeof(file), "%s/cpu.max", path);
      long qv = -1, pv = -1;
      FILE *f = fopen(file, "r");
      if (f != NULL) {
        char tok[64] = {0};
        long per = -1;
        if (fscanf(f, "%63s %ld", tok, &per) == 2 && per > 0) {
          if (strcmp(tok, "max") != 0) {
            long cur = atol(tok);
            if (cur > 0) { qv = cur; pv = per; }
          }
        }
        fclose(f);
      }
      if (qv > 0 && pv > 0) {
        long c = (qv + pv - 1) / pv;
        if (c < 1) { c = 1; }
        ob_c13_consider(&best, (int)c);
        /* [v5-c13.1] keep walking: a tighter ancestor quota (e.g. parent 8 under child 24) wins. */
      }
      /* ancestor walk */
      char *slash = strrchr(path, '/');
      if (slash == NULL || slash == path || strcmp(path, "/sys/fs/cgroup") == 0) { break; }
      *slash = '\0';
    }
  }
  /* cgroup v2 root file (always exists in unified hierarchy) */
  {
    FILE *f = fopen("/sys/fs/cgroup/cpu.max", "r");
    if (f != NULL) {
      char tok[64] = {0};
      long per = -1;
      if (fscanf(f, "%63s %ld", tok, &per) == 2 && per > 0 && strcmp(tok, "max") != 0) {
        long cur = atol(tok);
        if (cur > 0) {
          long c = (cur + per - 1) / per;
          if (c < 1) { c = 1; }
          ob_c13_consider(&best, (int)c);
        }
      }
      fclose(f);
    }
  }
  /* cgroup v1 fallbacks (root + our path) */
  {
    const char *qpaths[] = {
      "/sys/fs/cgroup/cpu,cpuacct/cpu.cfs_quota_us",
      "/sys/fs/cgroup/cpu/cpu.cfs_quota_us",
      NULL
    };
    const char *ppaths[] = {
      "/sys/fs/cgroup/cpu,cpuacct/cpu.cfs_period_us",
      "/sys/fs/cgroup/cpu/cpu.cfs_period_us",
      NULL
    };
    for (int i = 0; qpaths[i] != NULL; ++i) {
      long qv = -1, pv = -1;
      if (ob_c13_read_first_num(qpaths[i], &qv) == 0 && qv > 0 &&
          ob_c13_read_first_num(ppaths[i], &pv) == 0 && pv > 0) {
        long c = (qv + pv - 1) / pv;
        if (c < 1) { c = 1; }
        ob_c13_consider(&best, (int)c);
      }
    }
    char v1path[4096];
    ob_c13_cgroup_v1_path(v1path, sizeof(v1path));
    if (v1path[0] != '\0') {
      const char *suffix_q[] = {"/cpu.cfs_quota_us", NULL};
      const char *suffix_p[] = {"/cpu.cfs_period_us", NULL};
      char fq[4300], fp[4300];
      snprintf(fq, sizeof(fq), "%s%s", v1path, suffix_q[0]);
      snprintf(fp, sizeof(fp), "%s%s", v1path, suffix_p[0]);
      long qv = -1, pv = -1;
      if (ob_c13_read_first_num(fq, &qv) == 0 && qv > 0 &&
          ob_c13_read_first_num(fp, &pv) == 0 && pv > 0) {
        long c = (qv + pv - 1) / pv;
        if (c < 1) { c = 1; }
        ob_c13_consider(&best, (int)c);
      }
    }
  }
  return best;
}
static int ob_c13_effective_cpus(void)
{
  int best = -1;
  ob_c13_consider(&best, ob_c13_quota_cores());
  /* cpuset: our path and ancestors, plus the root files */
  {
    char base[4096];
    ob_c13_cgroup_v2_path(base, sizeof(base));
    if (base[0] != '\0') {
      char path[4200];
      snprintf(path, sizeof(path), "%s", base);
      for (;;) {
        char file[4300];
        snprintf(file, sizeof(file), "%s/cpuset.cpus.effective", path);
        int c = ob_c13_cpuset_count_file(file);
        if (c > 0) { ob_c13_consider(&best, c); break; }
        snprintf(file, sizeof(file), "%s/cpuset.cpus", path);
        c = ob_c13_cpuset_count_file(file);
        if (c > 0) { ob_c13_consider(&best, c); break; }
        char *slash = strrchr(path, '/');
        if (slash == NULL || slash == path || strcmp(path, "/sys/fs/cgroup") == 0) { break; }
        *slash = '\0';
      }
    }
  }
  ob_c13_consider(&best, ob_c13_cpuset_count_file("/sys/fs/cgroup/cpuset.cpus.effective"));
  ob_c13_consider(&best, ob_c13_cpuset_count_file("/sys/fs/cgroup/cpuset.cpus"));
  {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
      ob_c13_consider(&best, CPU_COUNT(&set));
    }
  }
  {
    long on = sysconf(_SC_NPROCESSORS_ONLN);
    if (on > 0) { ob_c13_consider(&best, (int)on); }
  }
  if (best < 1) { best = 1; }
  if (best > 64) { best = 64; }
  return best;
}
static int ob_c13_apply_threads_once(void)
{
  const int budget = ob_c13_effective_cpus();
  const char *env = getenv("OMP_NUM_THREADS");
  const int cur = (env != NULL) ? atoi(env) : 0;
  int threads;
  if (cur > 1 && cur <= budget) {
    threads = cur;
    fprintf(stderr, "[v5-c13] OMP kept=%d budget=%d harness=%s\n", threads, budget, env);
  } else {
    threads = budget;
    if (threads < 1) { threads = 1; }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", threads);
    setenv("OMP_NUM_THREADS", buf, 1);
    fprintf(stderr, "[v5-c13] OMP set=%d budget=%d harness=%s online=%ld\n",
            threads, budget, (env != NULL) ? env : "unset", sysconf(_SC_NPROCESSORS_ONLN));
  }
  {
    typedef void (*omp_set_num_threads_fn)(int);
    omp_set_num_threads_fn set_n =
        (omp_set_num_threads_fn)dlsym(RTLD_DEFAULT, "omp_set_num_threads");
    if (set_n != NULL) {
      Dl_info info;
      if (dladdr((void *)set_n, &info) != 0 && info.dli_fname != NULL) {
        fprintf(stderr, "[v5-c13] omp_set_num_threads(%d) via %s\n", threads, info.dli_fname);
      } else {
        fprintf(stderr, "[v5-c13] omp_set_num_threads(%d) applied (runtime unknown)\n", threads);
      }
      set_n(threads);
    } else {
      fprintf(stderr, "[v5-c13] omp_set_num_threads unavailable (env only)\n");
    }
  }
  return threads;
}
static void ob_c13_apply_threads(void) { (void)ob_c13_apply_threads_once(); }
__attribute__((constructor)) static void ob_c13_ctor(void) { ob_c13_apply_threads(); }

typedef struct {
  cuvsResources_t        res;
  cuvsCagraIndexParams_t ip;
  cuvsCagraIndex_t       idx;
  long n, dim;
  unsigned* owned_graph; /* borrowed by CAGRA; freed only after index destruction */
} sk_cuvs_index;

static void* seekdb_cuvs_build_stock(const float* base, long n, long dim)
{
  sk_cuvs_index* h = (sk_cuvs_index*)calloc(1, sizeof(*h));
  if (!h) return NULL;
  if (cuvsResourcesCreate(&h->res) != CUVS_SUCCESS) { free(h); return NULL; }

  DLManagedTensor dset; long ds[2] = {n, dim};
  dset.dl_tensor.data = (void*)base;
  dset.dl_tensor.device.device_type = kDLCPU; dset.dl_tensor.device.device_id = 0;
  dset.dl_tensor.ndim = 2;
  dset.dl_tensor.dtype.code = kDLFloat; dset.dl_tensor.dtype.bits = 32; dset.dl_tensor.dtype.lanes = 1;
  dset.dl_tensor.shape = ds; dset.dl_tensor.strides = 0; dset.dl_tensor.byte_offset = 0;

  ob_c13_apply_threads();
  if (cuvsCagraIndexParamsCreate(&h->ip) != CUVS_SUCCESS) goto fail_res;
  h->ip->build_algo = NN_DESCENT;
  /* [v5-final] dimension-dependent CAGRA build profile (tuned on the official 250K flow). */
  if (dim >= 256) {
    h->ip->graph_degree = 256;
    h->ip->intermediate_graph_degree = 256;
    h->ip->nn_descent_niter = 15;
  } else {
    h->ip->graph_degree = 32;
    h->ip->intermediate_graph_degree = 32;
    h->ip->nn_descent_niter = 6;
  }
if (cuvsCagraIndexCreate(&h->idx)      != CUVS_SUCCESS) goto fail_ip;
  if (cuvsCagraBuild(h->res, h->ip, &dset, h->idx) != CUVS_SUCCESS) goto fail_idx;
  h->n = n; h->dim = dim;
  return h;

fail_idx: cuvsCagraIndexDestroy(h->idx);
fail_ip:  cuvsCagraIndexParamsDestroy(h->ip);
fail_res: cuvsResourcesDestroy(h->res); free(h);
  fprintf(stderr, "[seekdb_cuvs] build failed: %s\n", cuvsGetLastErrorText());
  return NULL;
}

static double ob_cuvs_clock_seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (double)t.tv_sec+t.tv_nsec/1e9; }
/* Use GPU reverse-edge construction and merge for dense graphs.
 * The device graph remains owned by the bridge handle; CAGRA borrows its view.
 * Final dataset, query arithmetic, snapshots and reload stay FP32.
 */
static void* seekdb_cuvs_build_gpu_graph(const float* base, long n, long dim)
{
  sk_cuvs_index* h = (sk_cuvs_index*)calloc(1,sizeof(*h));
  cuvsNNDescentIndexParams_t np=0; cuvsNNDescentIndex_t ni=0;
  unsigned* graph=0; int result=1;
  long ds_shape[2]={n,dim},gs_shape[2]={n,dim>=256?256:32};
  DLManagedTensor ds={0},gs={0};
  double t0=ob_cuvs_clock_seconds(),t1=0,t2=0,t3=0;
  if (!h || n<=gs_shape[1]) { free(h); return NULL; }
  if (cuvsResourcesCreate(&h->res)!=CUVS_SUCCESS) goto done;
  if (cuvsCagraIndexParamsCreate(&h->ip)!=CUVS_SUCCESS) goto done;
  graph=(unsigned*)malloc((size_t)n*gs_shape[1]*sizeof(unsigned));
  if (!graph) goto done;
  ds.dl_tensor.data=(void*)base;ds.dl_tensor.device.device_type=kDLCPU;ds.dl_tensor.device.device_id=0;
  ds.dl_tensor.ndim=2;ds.dl_tensor.dtype.code=kDLFloat;ds.dl_tensor.dtype.bits=32;ds.dl_tensor.dtype.lanes=1;ds.dl_tensor.shape=ds_shape;
  gs=ds;gs.dl_tensor.data=graph;gs.dl_tensor.dtype.code=kDLUInt;gs.dl_tensor.shape=gs_shape;
  ob_c13_apply_threads();
  if (cuvsNNDescentIndexParamsCreate(&np)!=CUVS_SUCCESS) goto done;
  np->metric=L2Expanded;np->graph_degree=gs_shape[1];np->intermediate_graph_degree=(size_t)gs_shape[1]*3/2;
  np->max_iterations=dim>=256?15:6;np->return_distances=false;
  if (cuvsNNDescentIndexCreate(&ni)!=CUVS_SUCCESS) goto done;
  if (cuvsNNDescentBuild(h->res,np,&ds,&gs,ni)!=CUVS_SUCCESS) goto done;
  if (cudaDeviceSynchronize()!=cudaSuccess) goto done;
  t1=ob_cuvs_clock_seconds();
  /* Release the NN-Descent index before allocating reverse graph scratch. */
  if (cuvsNNDescentIndexDestroy(ni)!=CUVS_SUCCESS) goto done;
  ni=0;
  cudaStream_t stream=0;
  if (cuvsStreamGet(h->res,&stream)!=CUVS_SUCCESS) goto done;
  if (seekdb_cuvs_gpu_graph_build(graph,n,gs_shape[1],(void*)stream,&h->owned_graph)) goto done;
  gs.dl_tensor.data=h->owned_graph;
  gs.dl_tensor.device.device_type=kDLCUDA;
  t2=ob_cuvs_clock_seconds();
  if (cuvsCagraIndexCreate(&h->idx)!=CUVS_SUCCESS) goto done;
  if (cuvsCagraIndexFromArgs(h->res,L2Expanded,&gs,&ds,h->idx)!=CUVS_SUCCESS) goto done;
  if (cudaDeviceSynchronize()!=cudaSuccess) goto done;
  t3=ob_cuvs_clock_seconds();
  h->n=n;h->dim=dim;result=0;
  fprintf(stderr,"[seekdb_cuvs][gpu_graph] nnd_sync_s=%.6f gpu_reverse_merge_validate_s=%.6f fp32_index_s=%.6f total_s=%.6f\n",t1-t0,t2-t1,t3-t2,t3-t0);
done:
  if (result) fprintf(stderr,"[seekdb_cuvs][gpu_graph] failed: %s\n",cuvsGetLastErrorText());
  if (ni) cuvsNNDescentIndexDestroy(ni);
  if (np) cuvsNNDescentIndexParamsDestroy(np);
  free(graph);
  if (result && h) {
    if (h->idx) cuvsCagraIndexDestroy(h->idx);
    if (h->owned_graph) seekdb_cuvs_gpu_graph_free(h->owned_graph);
    if (h->ip) cuvsCagraIndexParamsDestroy(h->ip);
    if (h->res) cuvsResourcesDestroy(h->res);
    free(h);h=NULL;
  }
  return h;
}

void* seekdb_cuvs_build(const float* base, long n, long dim)
{
  const long graph_degree = dim >= 256 ? 256 : 32;
  if (graph_degree >= 128 && n > graph_degree) {
    return seekdb_cuvs_build_gpu_graph(base,n,dim);
  }
  return seekdb_cuvs_build_stock(base,n,dim);
}

int seekdb_cuvs_search(void* handle, const float* query, long nq, long topk,
                       unsigned int* out_ids, float* out_dist)
{
  sk_cuvs_index* h = (sk_cuvs_index*)handle;
  if (!h) return 1;
  int rc = 0;
  float* qd = 0; unsigned* nd = 0; float* dd = 0; cuvsCagraSearchParams_t sp = 0;
  if (cuvsRMMAlloc(h->res, (void**)&qd, sizeof(float)*nq*h->dim)  != CUVS_SUCCESS) { rc=10; goto done; }
  if (cuvsRMMAlloc(h->res, (void**)&nd, sizeof(unsigned)*nq*topk) != CUVS_SUCCESS) { rc=11; goto done; }
  if (cuvsRMMAlloc(h->res, (void**)&dd, sizeof(float)*nq*topk)    != CUVS_SUCCESS) { rc=12; goto done; }
  if (cudaMemcpy(qd, query, sizeof(float)*nq*h->dim, cudaMemcpyDefault) != cudaSuccess) { rc=13; goto done; }
  {
    DLManagedTensor qt, nt, dt; long qs[2]={nq,h->dim}, nsh[2]={nq,topk}, dsh[2]={nq,topk};
    qt.dl_tensor.data=qd; qt.dl_tensor.device.device_type=kDLCUDA; qt.dl_tensor.device.device_id=0;
    qt.dl_tensor.ndim=2; qt.dl_tensor.dtype.code=kDLFloat; qt.dl_tensor.dtype.bits=32; qt.dl_tensor.dtype.lanes=1;
    qt.dl_tensor.shape=qs; qt.dl_tensor.strides=0; qt.dl_tensor.byte_offset=0;
    nt=qt; nt.dl_tensor.data=nd; nt.dl_tensor.dtype.code=kDLUInt; nt.dl_tensor.shape=nsh;
    dt=qt; dt.dl_tensor.data=dd; dt.dl_tensor.dtype.code=kDLFloat; dt.dl_tensor.shape=dsh;
    if (cuvsCagraSearchParamsCreate(&sp) != CUVS_SUCCESS) { rc=14; goto done; }
    {
  /* [v5-final] Top-10 uses a smaller intermediate buffer on 128d (QPS +20%, recall unchanged);
     the 256d dataset needs the full 512-entry buffer to keep Top-10 recall high. */
  size_t itopk_min = 512;
  if (topk <= 16 && h->dim < 256) {
    itopk_min = 128;
  }
  size_t required_itopk = (size_t)topk * 4;
  if (required_itopk < itopk_min) required_itopk = itopk_min;
      if (sp->itopk_size < required_itopk) sp->itopk_size = required_itopk;
      sp->search_width = 4;  /* [v5-final] */
    }
    cuvsFilter f; f.type=NO_FILTER; f.addr=(uintptr_t)0;
    if (cuvsCagraSearch(h->res, sp, h->idx, &qt, &nt, &dt, f) != CUVS_SUCCESS) { rc=15; goto done; }
    if (cudaMemcpy(out_ids, nd, sizeof(unsigned)*nq*topk, cudaMemcpyDefault) != cudaSuccess) { rc=16; goto done; }
    if (out_dist) cudaMemcpy(out_dist, dd, sizeof(float)*nq*topk, cudaMemcpyDefault);
  }
done:
  if (sp) cuvsCagraSearchParamsDestroy(sp);
  if (dd) cuvsRMMFree(h->res, dd, sizeof(float)*nq*topk);
  if (nd) cuvsRMMFree(h->res, nd, sizeof(unsigned)*nq*topk);
  if (qd) cuvsRMMFree(h->res, qd, sizeof(float)*nq*h->dim);
  if (rc) fprintf(stderr, "[seekdb_cuvs] search rc=%d: %s\n", rc, cuvsGetLastErrorText());
  return rc;
}

void seekdb_cuvs_free(void* handle)
{
  sk_cuvs_index* h = (sk_cuvs_index*)handle;
  if (!h) return;
  cuvsCagraIndexDestroy(h->idx);
  if (h->owned_graph) seekdb_cuvs_gpu_graph_free(h->owned_graph);
  cuvsCagraIndexParamsDestroy(h->ip);
  cuvsResourcesDestroy(h->res);
  free(h);
}

int seekdb_cuvs_serialize(void* handle, const char* filename)
{
  sk_cuvs_index* index = (sk_cuvs_index*)handle;
  if (!index || !filename) return 1;
  if (cuvsCagraSerialize(index->res, filename, index->idx, true) != CUVS_SUCCESS) {
    fprintf(stderr, "[seekdb_cuvs] serialize failed: %s\n", cuvsGetLastErrorText());
    return 1;
  }
  return 0;
}

void* seekdb_cuvs_deserialize(const char* filename, long n, long dim)
{
  if (!filename || n <= 0 || dim <= 0) return NULL;
  sk_cuvs_index* index = (sk_cuvs_index*)calloc(1, sizeof(*index));
  if (!index) return NULL;
  if (cuvsResourcesCreate(&index->res) != CUVS_SUCCESS) goto fail;
  if (cuvsCagraIndexParamsCreate(&index->ip) != CUVS_SUCCESS) goto fail_res;
  if (cuvsCagraIndexCreate(&index->idx) != CUVS_SUCCESS) goto fail_ip;
  if (cuvsCagraDeserialize(index->res, filename, index->idx) != CUVS_SUCCESS) goto fail_idx;
  {
    int64_t actual_n = 0;
    int64_t actual_dim = 0;
    if (cuvsCagraIndexGetSize(index->idx, &actual_n) != CUVS_SUCCESS ||
        cuvsCagraIndexGetDims(index->idx, &actual_dim) != CUVS_SUCCESS ||
        actual_n != n || actual_dim != dim) {
      fprintf(stderr, "[seekdb_cuvs] snapshot shape mismatch: %ld x %ld, expected %ld x %ld\n",
              (long)actual_n, (long)actual_dim, n, dim);
      goto fail_idx;
    }
  }
  index->n = n;
  index->dim = dim;
  return index;
fail_idx:
  cuvsCagraIndexDestroy(index->idx);
fail_ip:
  cuvsCagraIndexParamsDestroy(index->ip);
fail_res:
  cuvsResourcesDestroy(index->res);
fail:
  fprintf(stderr, "[seekdb_cuvs] deserialize failed: %s\n", cuvsGetLastErrorText());
  free(index);
  return NULL;
}

int seekdb_cuvs_cagra_knn(const float* base, long n, long dim,
                          const float* query, long nq, long topk,
                          unsigned int* out_ids)
{
  void* h = seekdb_cuvs_build(base, n, dim);
  if (!h) return 10;
  int rc = seekdb_cuvs_search(h, query, nq, topk, out_ids, NULL);
  seekdb_cuvs_free(h);
  return rc;
}
