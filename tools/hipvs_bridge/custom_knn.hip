// Exact FP32 L2 kNN graph builder for CAGRA graph injection (cuvsCagraIndexFromArgs).
//  stage 1  dist_tile : register-tiled SGEMM-style kernel, D[q][j] = |x_q|^2 + |x_j|^2 - 2 x_q.x_j for a block of query rows
//  stage 2  select_topk: per-row top-K via sampled threshold + candidate compaction + bitonic sort
//                       (exact radix-select fallback when the sampled threshold under/over-shoots)
// Output: row-major uint32 [n][K], neighbours sorted by (distance, id), self excluded.
#include <hip/hip_runtime.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <chrono>

#define KNN_BM 128
#define KNN_BN 128
#define KNN_BK 16
#define KNN_CAP 2048
#define KNN_NSAMP 4096
#define KNN_INF_BITS 0x7f800000u
#ifndef KNN_SEL_THREADS
#define KNN_SEL_THREADS 256
#endif

__global__ __launch_bounds__(256) void knn_row_norms(const float* __restrict__ X, long n, int dim,
                                                      float* __restrict__ nrm)
{
  long i = (long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) {
    float s = 0.f;
    const float* p = X + (size_t)i * dim;
    for (int k = 0; k < dim; k++) s += p[k] * p[k];
    nrm[i] = s;
  }
}

__global__ __launch_bounds__(256) void knn_dist_tile(const float* __restrict__ X,
                                                      const float* __restrict__ nrm, long n, int dim,
                                                      long q0, int qb, float* __restrict__ C)
{
  __shared__ float As[KNN_BK][KNN_BM + 1];
  __shared__ float Bs[KNN_BK][KNN_BN + 1];
  const int tid = threadIdx.x;
  const int tx = tid & 15, ty = tid >> 4;
  const long jb = (long)blockIdx.x * KNN_BN;
  const int rowbase = blockIdx.y * KNN_BM;
  float acc[8][8];
  for (int i = 0; i < 8; i++)
    for (int j = 0; j < 8; j++) acc[i][j] = 0.f;
  const int lr = tid >> 1, lc = (tid & 1) * 8;
  const bool vec = ((dim & 3) == 0);
  for (int k0 = 0; k0 < dim; k0 += KNN_BK) {
    {
      const int qr = rowbase + lr;
      const float* src = X + (size_t)(q0 + qr) * dim + k0 + lc;
      if (vec && qr < qb && k0 + lc + 8 <= dim) {
        const float4 v0 = *reinterpret_cast<const float4*>(src);
        const float4 v1 = *(reinterpret_cast<const float4*>(src) + 1);
        As[lc + 0][lr] = v0.x; As[lc + 1][lr] = v0.y; As[lc + 2][lr] = v0.z; As[lc + 3][lr] = v0.w;
        As[lc + 4][lr] = v1.x; As[lc + 5][lr] = v1.y; As[lc + 6][lr] = v1.z; As[lc + 7][lr] = v1.w;
      } else {
        for (int i = 0; i < 8; i++) {
          float v = 0.f;
          if (qr < qb && k0 + lc + i < dim) v = src[i];
          As[lc + i][lr] = v;
        }
      }
    }
    {
      const long jr = jb + lr;
      const float* src = X + (size_t)jr * dim + k0 + lc;
      if (vec && jr < n && k0 + lc + 8 <= dim) {
        const float4 v0 = *reinterpret_cast<const float4*>(src);
        const float4 v1 = *(reinterpret_cast<const float4*>(src) + 1);
        Bs[lc + 0][lr] = v0.x; Bs[lc + 1][lr] = v0.y; Bs[lc + 2][lr] = v0.z; Bs[lc + 3][lr] = v0.w;
        Bs[lc + 4][lr] = v1.x; Bs[lc + 5][lr] = v1.y; Bs[lc + 6][lr] = v1.z; Bs[lc + 7][lr] = v1.w;
      } else {
        for (int i = 0; i < 8; i++) {
          float v = 0.f;
          if (jr < n && k0 + lc + i < dim) v = src[i];
          Bs[lc + i][lr] = v;
        }
      }
    }
    __syncthreads();
    for (int kk = 0; kk < KNN_BK; kk++) {
      float a[8], b[8];
      for (int i = 0; i < 8; i++) a[i] = As[kk][ty + 16 * i];
      for (int j = 0; j < 8; j++) b[j] = Bs[kk][tx + 16 * j];
      for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++) acc[i][j] += a[i] * b[j];
    }
    __syncthreads();
  }
  for (int i = 0; i < 8; i++) {
    const int q = rowbase + ty + 16 * i;
    if (q >= qb) continue;
    const float nq = nrm[q0 + q];
    for (int j = 0; j < 8; j++) {
      const long jj = jb + tx + 16 * j;
      if (jj < n) {
        float d = nq + nrm[jj] - 2.f * acc[i][j];
        d = d > 0.f ? d : 0.f;
        C[(size_t)q * n + jj] = d;
      }
    }
  }
}

// k-th smallest (0-based rank) of unsigned keys via 4 x 8-bit radix passes; all threads of the block participate.
__device__ uint32_t knn_radix_select(const uint32_t* a, long cnt, long rank, uint32_t* hist, long* sh)
{
  const int tid = threadIdx.x;
  uint32_t prefix = 0, mask = 0;
  long r = rank;
  for (int shift = 24; shift >= 0; shift -= 8) {
    for (int b = tid; b < 256; b += blockDim.x) hist[b] = 0;
    __syncthreads();
    for (long i = tid; i < cnt; i += blockDim.x) {
      const uint32_t v = a[i];
      if ((v & mask) == prefix) atomicAdd(&hist[(v >> shift) & 255u], 1u);
    }
    __syncthreads();
    if (tid == 0) {
      long acc = 0;
      int b = 0;
      for (; b < 255; b++) {
        if (acc + (long)hist[b] > r) break;
        acc += (long)hist[b];
      }
      sh[0] = b;
      sh[1] = r - acc;
    }
    __syncthreads();
    prefix |= ((uint32_t)sh[0]) << shift;
    mask |= 0xFFu << shift;
    r = sh[1];
    __syncthreads();
  }
  return prefix;
}

__global__ __launch_bounds__(256) void knn_select_topk(float* __restrict__ tile, long n, int K, long q0,
                                                        uint32_t* __restrict__ graph, int stride, int m)
{
  __shared__ uint64_t cand[KNN_CAP];
  // the sample buffer is only needed before the candidate buffer is first written, so they share LDS
  // (smaller LDS footprint => more resident blocks per CU => better latency hiding on the row scans)
  uint32_t* samp = reinterpret_cast<uint32_t*>(cand);
  static_assert(KNN_NSAMP * sizeof(uint32_t) <= KNN_CAP * sizeof(uint64_t), "sample buffer must fit in cand");
  __shared__ uint32_t hist[256];
  __shared__ long sh[2];
  __shared__ int sh_cnt;
  __shared__ int sh_tie;
  const int tid = threadIdx.x;
  const int r = blockIdx.x;
  const long q = q0 + r;
  uint32_t* row = reinterpret_cast<uint32_t*>(tile + (size_t)r * n);
  if (tid == 0) {
    row[q] = KNN_INF_BITS;  // exclude self
    sh_cnt = 0;
  }
  __syncthreads();
  uint32_t tau;
  if (n - 1 <= KNN_CAP) {
    tau = KNN_INF_BITS;
  } else {
    const long S = (n + stride - 1) / stride;
    for (long i = tid; i < S; i += blockDim.x) samp[i] = row[i * stride];
    __syncthreads();
    tau = knn_radix_select(samp, S, m, hist, sh);
  }
  if ((n & 3) == 0) {
    const uint4* row4 = reinterpret_cast<const uint4*>(row);
    for (long j4 = tid; j4 < (n >> 2); j4 += blockDim.x) {
      const uint4 v = row4[j4];
      const uint32_t kk[4] = {v.x, v.y, v.z, v.w};
      for (int e = 0; e < 4; e++) {
        const uint32_t key = kk[e];
        if (key <= tau && key < KNN_INF_BITS) {
          const int pos = atomicAdd(&sh_cnt, 1);
          if (pos < KNN_CAP) cand[pos] = ((uint64_t)key << 32) | (uint64_t)(uint32_t)(j4 * 4 + e);
        }
      }
    }
  } else {
    for (long j = tid; j < n; j += blockDim.x) {
      const uint32_t key = row[j];
      if (key <= tau && key < KNN_INF_BITS) {
        const int pos = atomicAdd(&sh_cnt, 1);
        if (pos < KNN_CAP) cand[pos] = ((uint64_t)key << 32) | (uint64_t)(uint32_t)j;
      }
    }
  }
  __syncthreads();
  int cnt = sh_cnt;
  if (cnt < K || cnt > KNN_CAP) {
    // exact path: strictly-smaller keys (at most K-1 of them), then fill with keys equal to the K-th value
    tau = knn_radix_select(row, n, K - 1, hist, sh);
    if (tid == 0) { sh_cnt = 0; sh_tie = 0; }
    __syncthreads();
    for (long j = tid; j < n; j += blockDim.x) {
      const uint32_t key = row[j];
      if (key < tau) {
        const int pos = atomicAdd(&sh_cnt, 1);
        cand[pos] = ((uint64_t)key << 32) | (uint64_t)(uint32_t)j;
      }
    }
    __syncthreads();
    const int less = sh_cnt;
    const int need = K - less;
    for (long j = tid; j < n; j += blockDim.x) {
      const uint32_t key = row[j];
      if (key == tau && key < KNN_INF_BITS) {
        const int t = atomicAdd(&sh_tie, 1);
        if (t < need) cand[less + t] = ((uint64_t)key << 32) | (uint64_t)(uint32_t)j;
      }
    }
    __syncthreads();
    cnt = K;
  }
  if (cnt > KNN_CAP) cnt = KNN_CAP;
  int P = 256;  // sort only the smallest power of two that holds the candidates (>= K is guaranteed by cnt >= K)
  while (P < cnt) P <<= 1;
  for (int i = cnt + tid; i < P; i += blockDim.x) cand[i] = ~0ull;
  __syncthreads();
  for (int k = 2; k <= P; k <<= 1) {
    for (int j = k >> 1; j > 0; j >>= 1) {
      for (int i = tid; i < P; i += blockDim.x) {
        const int ixj = i ^ j;
        if (ixj > i) {
          const bool up = ((i & k) == 0);
          const uint64_t x = cand[i], y = cand[ixj];
          if ((x > y) == up) {
            cand[i] = y;
            cand[ixj] = x;
          }
        }
      }
      __syncthreads();
    }
  }
  for (int t = tid; t < K; t += blockDim.x) graph[(size_t)q * K + t] = (uint32_t)(cand[t] & 0xffffffffull);
}

// d_x: device FP32 [n][dim]; d_graph: device uint32 [n][K]. Returns 0 on success.
extern "C" int seekdb_custom_knn_graph(const float* d_x, long n, int dim, int K, uint32_t* d_graph)
{
  if (K <= 0 || K > 512 || n < (long)K + 1 || dim <= 0) return 1;
  long QB = 128;  // keeps the distance tile at 128MB so peak VRAM stays near the stock build
  if (const char* e = getenv("SEEKDB_KNN_QB")) {
    const long v = atol(e);
    if (v >= KNN_BM) QB = v;
  }
  float* d_nrm = nullptr;
  float* d_tile = nullptr;
  if (hipMalloc(&d_nrm, (size_t)n * sizeof(float)) != hipSuccess) return 2;
  if (hipMalloc(&d_tile, (size_t)QB * n * sizeof(float)) != hipSuccess) {
    (void)hipFree(d_nrm);
    return 3;
  }
  const int stride = (int)((n + KNN_NSAMP - 1) / KNN_NSAMP);
  const long S = (n + stride - 1) / stride;
  int m = std::max(16, (3 * K + stride - 1) / stride);  // >= 16 keeps the sampled-threshold count variance low
  if (m > S - 1) m = (int)(S - 1);
  if (m < 1) m = 1;
  if (const char* em = getenv("SEEKDB_KNN_M")) m = std::max(1, std::min<int>((int)S - 1, atoi(em)));
  hipLaunchKernelGGL(knn_row_norms, dim3((unsigned)((n + 255) / 256)), dim3(256), 0, 0, d_x, n, dim, d_nrm);
  const bool timing = getenv("SEEKDB_KNN_TIMING") != nullptr;
  double t_dist = 0, t_sel = 0;
  auto now = []() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  for (long q0 = 0; q0 < n; q0 += QB) {
    const int qb = (int)std::min<long>(QB, n - q0);
    double a = 0, b = 0, c = 0;
    if (timing) { (void)hipDeviceSynchronize(); a = now(); }
    hipLaunchKernelGGL(knn_dist_tile, dim3((unsigned)((n + KNN_BN - 1) / KNN_BN), (unsigned)((qb + KNN_BM - 1) / KNN_BM)),
                       dim3(256), 0, 0, d_x, d_nrm, n, dim, q0, qb, d_tile);
    if (timing) { (void)hipDeviceSynchronize(); b = now(); }
    hipLaunchKernelGGL(knn_select_topk, dim3((unsigned)qb), dim3(KNN_SEL_THREADS), 0, 0, d_tile, n, K, q0, d_graph, stride, m);
    if (timing) { (void)hipDeviceSynchronize(); c = now(); t_dist += b - a; t_sel += c - b; }
  }
  if (timing) fprintf(stderr, "[seekdb_custom_knn] dist=%.0f ms select=%.0f ms (QB=%ld)\n", t_dist, t_sel, QB);
  const hipError_t e1 = hipGetLastError();
  const hipError_t e2 = hipDeviceSynchronize();
  (void)hipFree(d_tile);
  (void)hipFree(d_nrm);
  if (e1 != hipSuccess || e2 != hipSuccess) {
    fprintf(stderr, "[seekdb_custom_knn] hip error launch=%d sync=%d\n", (int)e1, (int)e2);
    return 4;
  }
  return 0;
}

// ---------------------------------------------------------------------------------------------------------
// CAGRA-style graph optimisation on the GPU (port of cuVS graph_core.cuh semantics):
//   1. rank-based 2-hop detour counting: for edge A->B at rank b, count neighbours D of A at rank a < b whose
//      own kNN row contains B; keep the Kout edges with the fewest detours (ties: lower rank).
//   2. reverse graph: for k = 0..Kout-1 append src to dest's reverse list (capped at Kout).
//   3. merge: first Kout/2 pruned edges are protected; the rest of the row is the reverse edges (ascending slot
//      order, skipping ids already in the protected half) followed by the remaining pruned edges.
// ---------------------------------------------------------------------------------------------------------
#define OPT_HASH 1024u
#define OPT_EMPTY 0xFFFFFFFFu

__device__ __forceinline__ uint32_t opt_slot(uint32_t id) { return (id * 2654435761u) >> 22; }

__device__ __forceinline__ int opt_lookup(const uint32_t* tab, uint32_t id)
{
  uint32_t h = opt_slot(id);
  for (;;) {
    const uint32_t v = tab[h];
    if (v == OPT_EMPTY) return -1;
    if ((v >> 9) == id) return (int)(v & 511u);
    h = (h + 1u) & (OPT_HASH - 1u);
  }
}

__global__ __launch_bounds__(256) void knn_prune(const uint32_t* __restrict__ knn, long n, int Kin, int Kout,
                                                  uint32_t* __restrict__ pruned)
{
  __shared__ uint32_t ids[512];
  __shared__ uint32_t tab[OPT_HASH];
  __shared__ uint32_t cnt[512];
  __shared__ uint32_t keys[512];
  const int tid = threadIdx.x;
  const int lane = tid & 31, warp = tid >> 5;
  const long node = blockIdx.x;
  for (int i = tid; i < 512; i += blockDim.x) {
    ids[i] = i < Kin ? knn[(size_t)node * Kin + i] : 0u;
    cnt[i] = 0u;
  }
  for (int i = tid; i < (int)OPT_HASH; i += blockDim.x) tab[i] = OPT_EMPTY;
  __syncthreads();
  for (int i = tid; i < Kin; i += blockDim.x) {
    const uint32_t id = ids[i];
    uint32_t h = opt_slot(id);
    for (;;) {
      const uint32_t prev = atomicCAS(&tab[h], OPT_EMPTY, (id << 9) | (uint32_t)i);
      if (prev == OPT_EMPTY) break;
      h = (h + 1u) & (OPT_HASH - 1u);
    }
  }
  __syncthreads();
  const int nwarps = blockDim.x >> 5;
  for (int a = warp; a < Kin - 1; a += nwarps) {
    const uint32_t* rowD = knn + (size_t)ids[a] * Kin;
    for (int j = lane; j < Kin; j += 32) {
      const int r = opt_lookup(tab, rowD[j]);
      if (r > a) atomicAdd(&cnt[r], 1u);
    }
  }
  __syncthreads();
  for (int i = tid; i < 512; i += blockDim.x) keys[i] = i < Kin ? ((cnt[i] << 9) | (uint32_t)i) : 0xFFFFFFFFu;
  __syncthreads();
  for (int k = 2; k <= 512; k <<= 1) {
    for (int j = k >> 1; j > 0; j >>= 1) {
      for (int i = tid; i < 512; i += blockDim.x) {
        const int ixj = i ^ j;
        if (ixj > i) {
          const bool up = ((i & k) == 0);
          const uint32_t x = keys[i], y = keys[ixj];
          if ((x > y) == up) {
            keys[i] = y;
            keys[ixj] = x;
          }
        }
      }
      __syncthreads();
    }
  }
  for (int t = tid; t < Kout; t += blockDim.x) pruned[(size_t)node * Kout + t] = ids[keys[t] & 511u];
}

__global__ __launch_bounds__(256) void knn_rev_fill(const uint32_t* __restrict__ pruned, long n, int Kout, int k,
                                                     int* __restrict__ rev_cnt, uint32_t* __restrict__ rev)
{
  const long i = (long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  const uint32_t dest = pruned[(size_t)i * Kout + k];
  const int pos = atomicAdd(&rev_cnt[dest], 1);
  if (pos < Kout) rev[(size_t)dest * Kout + pos] = (uint32_t)i;
}

// In-place merge: row i of `graph` holds the pruned edges on entry and the final optimised row on exit. The
// unprotected pruned tail is copied to registers/scratch first because the new row overwrites it.
__global__ __launch_bounds__(256) void knn_merge(uint32_t* __restrict__ graph, const uint32_t* __restrict__ rev,
                                                  const int* __restrict__ rev_cnt, long n, int Kout)
{
  const long i = (long)blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  const int prot = Kout / 2;
  const int cap = Kout - prot;
  uint32_t* o = graph + (size_t)i * Kout;
  uint32_t tail[256];  // Kout <= 512 => Kout - Kout/2 <= 256
  const int tail_n = Kout - prot;
  for (int t = 0; t < tail_n; t++) tail[t] = o[prot + t];
  int w = 0;
  const int rc = rev_cnt[i] < Kout ? rev_cnt[i] : Kout;
  for (int s = 0; s < rc && w < cap; s++) {
    const uint32_t rv = rev[(size_t)i * Kout + s];
    bool dup = false;
    for (int t = 0; t < prot && !dup; t++) dup = (o[t] == rv);
    for (int q = 0; q < w && !dup; q++) dup = (o[prot + q] == rv);
    if (!dup) o[prot + w++] = rv;
  }
  for (int t = 0; t < tail_n && w < cap; t++) {
    const uint32_t c = tail[t];
    bool dup = false;
    for (int q = 0; q < w && !dup; q++) dup = (o[prot + q] == c);
    if (!dup) o[prot + w++] = c;
  }
}

// Builds the optimised CAGRA graph device-side. *d_out is a hipMalloc'ed uint32 [n][Kout] owned by the caller
// (release with seekdb_custom_free_dev). Kout <= Kin <= 512, n < 2^23.
extern "C" int seekdb_custom_cagra_graph(const float* d_x, long n, int dim, int Kin, int Kout, uint32_t** d_out)
{
  if (Kout < 2 || Kout > Kin || Kin > 512 || n >= (1L << 23) - 1) return 1;
  uint32_t* d_knn = nullptr;
  uint32_t* d_pruned = nullptr;
  uint32_t* d_rev = nullptr;
  int* d_cnt = nullptr;
  int rc = 0;
  if (hipMalloc(&d_knn, (size_t)n * Kin * sizeof(uint32_t)) != hipSuccess) return 2;
  rc = seekdb_custom_knn_graph(d_x, n, dim, Kin, d_knn);
  if (rc == 0 && hipMalloc(&d_pruned, (size_t)n * Kout * sizeof(uint32_t)) != hipSuccess) rc = 3;
  if (rc == 0) {
    hipLaunchKernelGGL(knn_prune, dim3((unsigned)n), dim3(256), 0, 0, d_knn, n, Kin, Kout, d_pruned);
    (void)hipDeviceSynchronize();
  }
  (void)hipFree(d_knn);
  if (rc == 0 && (hipMalloc(&d_rev, (size_t)n * Kout * sizeof(uint32_t)) != hipSuccess ||
                  hipMalloc(&d_cnt, (size_t)n * sizeof(int)) != hipSuccess))
    rc = 4;
  if (rc == 0) {
    (void)hipMemset(d_cnt, 0, (size_t)n * sizeof(int));
    const unsigned blocks = (unsigned)((n + 255) / 256);
    for (int k = 0; k < Kout; k++)
      hipLaunchKernelGGL(knn_rev_fill, dim3(blocks), dim3(256), 0, 0, d_pruned, n, Kout, k, d_cnt, d_rev);
    hipLaunchKernelGGL(knn_merge, dim3(blocks), dim3(256), 0, 0, d_pruned, d_rev, d_cnt, n, Kout);
    const hipError_t e1 = hipGetLastError();
    const hipError_t e2 = hipDeviceSynchronize();
    if (e1 != hipSuccess || e2 != hipSuccess) rc = 5;
  }
  if (d_rev) (void)hipFree(d_rev);
  if (d_cnt) (void)hipFree(d_cnt);
  if (rc != 0) {
    if (d_pruned) (void)hipFree(d_pruned);
    return rc;
  }
  *d_out = d_pruned;
  return 0;
}

extern "C" void seekdb_custom_free_dev(void* p) { if (p) (void)hipFree(p); }
