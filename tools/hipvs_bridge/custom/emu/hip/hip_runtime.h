// Minimal CPU emulation of the HIP subset used by custom_knn.hip, so kernel logic can be tested without a GPU.
// Blocks run sequentially; each block runs blockDim.x real threads with a barrier for __syncthreads().
#pragma once
#include <pthread.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <tuple>
#include <vector>

#define __global__
#define __device__
#define __host__
#define __forceinline__ inline
#define __shared__ static
#define __launch_bounds__(x)
#define __restrict__ __restrict

struct float4 { float x, y, z, w; };
struct uint4 { unsigned x, y, z, w; };
struct dim3 {
  unsigned x, y, z;
  dim3(unsigned x_ = 1, unsigned y_ = 1, unsigned z_ = 1) : x(x_), y(y_), z(z_) {}
};
static thread_local dim3 threadIdx;
static thread_local dim3 blockIdx;
static dim3 blockDim, gridDim;
static pthread_barrier_t* g_emu_bar = nullptr;

inline void __syncthreads() { pthread_barrier_wait(g_emu_bar); }
inline unsigned atomicAdd(unsigned* p, unsigned v) { return __atomic_fetch_add(p, v, __ATOMIC_RELAXED); }
inline int atomicAdd(int* p, int v) { return __atomic_fetch_add(p, v, __ATOMIC_RELAXED); }

typedef int hipError_t;
enum { hipSuccess = 0 };
template <typename T>
hipError_t hipMalloc(T** p, size_t s) {
  *p = (T*)malloc(s);
  return *p ? 0 : 1;
}
inline hipError_t hipFree(void* p) {
  free(p);
  return 0;
}
inline hipError_t hipDeviceSynchronize() { return 0; }
inline hipError_t hipGetLastError() { return 0; }

template <typename F, typename... A>
void hipLaunchKernelGGL(F kernel, dim3 grid, dim3 block, size_t, void*, A... args) {
  gridDim = grid;
  blockDim = block;
  std::tuple<A...> tup(args...);
  for (unsigned by = 0; by < grid.y; by++) {
    for (unsigned bx = 0; bx < grid.x; bx++) {
      pthread_barrier_t bar;
      pthread_barrier_init(&bar, nullptr, block.x);
      g_emu_bar = &bar;
      std::vector<std::thread> th;
      th.reserve(block.x);
      for (unsigned t = 0; t < block.x; t++) {
        th.emplace_back([&, t]() {
          threadIdx = dim3(t, 0, 0);
          blockIdx = dim3(bx, by, 0);
          std::apply(kernel, tup);
        });
      }
      for (auto& x : th) x.join();
      pthread_barrier_destroy(&bar);
    }
  }
}

inline unsigned atomicCAS(unsigned* p, unsigned expected, unsigned desired) {
  __atomic_compare_exchange_n(p, &expected, desired, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
  return expected;
}
inline hipError_t hipMemset(void* p, int v, size_t s) {
  memset(p, v, s);
  return 0;
}
