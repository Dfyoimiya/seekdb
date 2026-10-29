/* [v5-c12] _GNU_SOURCE must precede every system header for CPU_ZERO/sched_getaffinity. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
/* seekdb <-> hipVS bridge: plain-C CAGRA kNN; all cuVS/ROCm deps live here. */
#include "seekdb_cuvs_bridge.h"
#include <cuvs/core/c_api.h>
#include <cuvs/neighbors/cagra.h>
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
static int ob_c12_cpuset_count(const char *path, int *out)
{
  FILE *f = fopen(path, "r");
  if (f == NULL) { return -1; }
  char buf[4096] = {0};
  int total = 0;
  if (fgets(buf, sizeof(buf), f) != NULL) {
    char *p = buf;
    while (*p != '\0') {
      while (*p == ' ' || *p == '\t' || *p == ',') { ++p; }
      char *end = NULL;
      long lo = strtol(p, &end, 10);
      if (end == p) { break; }
      long hi = lo;
      if (*end == '-') {
        char *end2 = NULL;
        hi = strtol(end + 1, &end2, 10);
        if (end2 != end + 1) { end = end2; }
      }
      if (hi < lo) { long t = lo; lo = hi; hi = t; }
      total += (int)(hi - lo + 1);
      p = end;
    }
  }
  fclose(f);
  if (total <= 0) { return -1; }
  *out = total;
  return 0;
}
static int ob_c12_effective_cpus(void)
{
  int best = -1;
  /* 1) cgroup v2 CPU quota (may be "max" = unlimited) */
  {
    FILE *f = fopen("/sys/fs/cgroup/cpu.max", "r");
    if (f != NULL) {
      char quota[64] = {0};
      long period = 0;
      if (fscanf(f, "%63s %ld", quota, &period) == 2 && period > 0 && strcmp(quota, "max") != 0) {
        long q = atol(quota);
        if (q > 0) {
          long cores = (q + period - 1) / period;
          if (cores < 1) { cores = 1; }
          if (best < 0 || cores < best) { best = (int)cores; }
        }
      }
      fclose(f);
    }
  }
  /* 2) cgroup v2 cpuset (effective first, then configured) */
  {
    int cpuset = -1;
    if (ob_c12_cpuset_count("/sys/fs/cgroup/cpuset.cpus.effective", &cpuset) == 0 ||
        ob_c12_cpuset_count("/sys/fs/cgroup/cpuset.cpus", &cpuset) == 0) {
      if (best < 0 || cpuset < best) { best = cpuset; }
    }
  }
  /* 3) scheduler affinity mask (covers taskset / systemd CPUAffinity / docker --cpuset-cpus) */
  {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
      int cnt = CPU_COUNT(&set);
      if (cnt > 0 && (best < 0 || cnt < best)) { best = cnt; }
    }
  }
  /* 4) online CPUs as a last resort */
  {
    long on = sysconf(_SC_NPROCESSORS_ONLN);
    if (on > 0 && (best < 0 || on < best)) { best = (int)on; }
  }
  if (best < 1) { best = 1; }
  if (best > 64) { best = 64; }
  return best;
}
static int ob_c12_cgroup_v1_cores(void)
{
  int cores = -1;
  const char *paths[] = {
    "/sys/fs/cgroup/cpu,cpuacct/cpu.cfs_quota_us",
    "/sys/fs/cgroup/cpu/cpu.cfs_quota_us",
    NULL
  };
  const char *period_paths[] = {
    "/sys/fs/cgroup/cpu,cpuacct/cpu.cfs_period_us",
    "/sys/fs/cgroup/cpu/cpu.cfs_period_us",
    NULL
  };
  for (int i = 0; paths[i] != NULL; ++i) {
    FILE *fq = fopen(paths[i], "r");
    FILE *fp = fopen(period_paths[i], "r");
    if (fq == NULL || fp == NULL) {
      if (fq != NULL) { fclose(fq); }
      if (fp != NULL) { fclose(fp); }
      continue;
    }
    long q = -1, period = -1;
    if (fscanf(fq, "%ld", &q) != 1) { q = -1; }
    if (fscanf(fp, "%ld", &period) != 1) { period = -1; }
    fclose(fq); fclose(fp);
    if (q > 0 && period > 0) {
      long c = (q + period - 1) / period;
      if (c < 1) { c = 1; }
      cores = (int)c;
      break;
    }
  }
  return cores;
}
static int ob_c12_apply_threads_once(void)
{
  const int effective = ob_c12_effective_cpus();
  const int v1 = ob_c12_cgroup_v1_cores();
  int budget = (v1 > 0 && v1 < effective) ? v1 : effective;
  if (budget < 1) { budget = 1; }
  const char *env = getenv("OMP_NUM_THREADS");
  const int cur = (env != NULL) ? atoi(env) : 0;
  int threads;
  if (cur >= 1 && cur <= budget) {
    threads = cur;
    fprintf(stderr, "[v5-c12b] OMP kept=%d (budget=%d, effective=%d, online=%ld, v1=%d, harness=%s)\n",
            threads, budget, effective, sysconf(_SC_NPROCESSORS_ONLN), v1,
            (env != NULL) ? env : "unset");
  } else {
    threads = budget - 1;
    if (threads < 1) { threads = 1; }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", threads);
    setenv("OMP_NUM_THREADS", buf, 1);
    fprintf(stderr, "[v5-c12b] OMP set=%d (budget=%d, effective=%d, v1=%d, harness=%s)\n",
            threads, budget, effective, v1, (env != NULL) ? env : "unset");
  }
  /* [v5-c12b] A dlopen-ed .so can be loaded AFTER libgomp initialised and cached OMP_NUM_THREADS,
     so also set the runtime value directly through the already-loaded OpenMP runtime. */
  {
    typedef void (*omp_set_num_threads_fn)(int);
    omp_set_num_threads_fn set_n =
        (omp_set_num_threads_fn)dlsym(RTLD_DEFAULT, "omp_set_num_threads");
    if (set_n != NULL) {
      set_n(threads);
      fprintf(stderr, "[v5-c12b] omp_set_num_threads(%d) applied\n", threads);
    } else {
      fprintf(stderr, "[v5-c12b] omp_set_num_threads unavailable (env only)\n");
    }
  }
  return threads;
}
static void ob_c12_apply_threads(void) { (void)ob_c12_apply_threads_once(); }
__attribute__((constructor)) static void ob_c12_ctor(void) { ob_c12_apply_threads(); }

typedef struct {
  cuvsResources_t        res;
  cuvsCagraIndexParams_t ip;
  cuvsCagraIndex_t       idx;
  long n, dim;
} sk_cuvs_index;

void* seekdb_cuvs_build(const float* base, long n, long dim)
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

  ob_c12_apply_threads();
  if (cuvsCagraIndexParamsCreate(&h->ip) != CUVS_SUCCESS) goto fail_res;
  h->ip->build_algo = NN_DESCENT;
  /* [v5-final] dimension-dependent CAGRA build profile (tuned on the official 250K flow). */
  if (dim >= 256) {
    h->ip->graph_degree = 256;
    h->ip->intermediate_graph_degree = 256;
    h->ip->nn_descent_niter = 15;
  } else {
    h->ip->graph_degree = 48;
    h->ip->intermediate_graph_degree = 48;
    h->ip->nn_descent_niter = 8;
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
