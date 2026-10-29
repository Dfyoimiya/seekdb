// GPU microbenchmark + correctness check for seekdb_custom_knn_graph (run on the AMD instance).
// build: hipcc -x hip -O3 --offload-arch=gfx1100 -fopenmp test_custom_knn_gpu.cpp ../custom_knn.hip -o knn_gpu
// usage: knn_gpu <base.f32> <n> <dim> <K> [check_rows]
#include <hip/hip_runtime.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>
#include <algorithm>

extern "C" int seekdb_custom_knn_graph(const float* d_x, long n, int dim, int K, uint32_t* d_graph);

int main(int argc, char** argv) {
  if (argc < 5) { fprintf(stderr, "usage: knn_gpu base.f32 n dim K [check_rows]\n"); return 1; }
  long n = atol(argv[2]);
  int dim = atoi(argv[3]), K = atoi(argv[4]);
  int check_rows = argc > 5 ? atoi(argv[5]) : 200;
  std::vector<float> x((size_t)n * dim);
  FILE* f = fopen(argv[1], "rb");
  if (!f || fread(x.data(), sizeof(float), x.size(), f) != x.size()) { fprintf(stderr, "read fail\n"); return 1; }
  fclose(f);
  float* dx = nullptr; uint32_t* dg = nullptr;
  (void)hipMalloc(&dx, x.size() * sizeof(float));
  (void)hipMalloc(&dg, (size_t)n * K * sizeof(uint32_t));
  (void)hipMemcpy(dx, x.data(), x.size() * sizeof(float), hipMemcpyHostToDevice);
  for (int rep = 0; rep < 2; rep++) {
    auto t0 = std::chrono::steady_clock::now();
    int rc = seekdb_custom_knn_graph(dx, n, dim, K, dg);
    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double tflop = 2.0 * (double)n * n * dim / 1e12;
    printf("run%d rc=%d time=%.1f ms  (distance GEMM equivalent %.2f TFLOP/s)\n", rep, rc, ms, tflop / (ms / 1e3));
    if (rc) return 1;
  }
  std::vector<uint32_t> graph((size_t)n * K);
  (void)hipMemcpy(graph.data(), dg, graph.size() * sizeof(uint32_t), hipMemcpyDeviceToHost);
  long bad_range = 0, self = 0, dup = 0, unsorted = 0, worse = 0, total = 0;
  #pragma omp parallel for reduction(+:bad_range,self,dup,unsorted,worse,total)
  for (int t = 0; t < check_rows; t++) {
    long i = (long)(((uint64_t)t * 2654435761ull) % (uint64_t)n);
    std::vector<std::pair<double, long>> d(n);
    for (long j = 0; j < n; j++) {
      double s = 0;
      for (int k = 0; k < dim; k++) { double df = (double)x[i*dim+k] - x[j*dim+k]; s += df*df; }
      d[j] = {j == i ? 1e300 : s, j};
    }
    std::nth_element(d.begin(), d.begin() + K, d.end());
    std::sort(d.begin(), d.begin() + K);
    const double kth = d[K-1].first;
    std::set<uint32_t> seen;
    double prev = -1;
    for (int k = 0; k < K; k++) {
      uint32_t id = graph[(size_t)i*K + k];
      if (id >= (uint32_t)n) { bad_range++; continue; }
      if ((long)id == i) self++;
      if (!seen.insert(id).second) dup++;
      double dd = 0; for (int c = 0; c < dim; c++) { double df = (double)x[i*dim+c] - x[(size_t)id*dim+c]; dd += df*df; }
      if (dd < prev - 1e-3 * (1 + prev)) unsorted++;
      prev = dd;
      if (dd > kth * (1 + 1e-4) + 1e-6) worse++;
      total++;
    }
  }
  printf("checked rows=%d entries=%ld bad_range=%ld self=%ld dup=%ld unsorted=%ld worse_than_kth=%ld\n",
         check_rows, total, bad_range, self, dup, unsorted, worse);
  bool ok = bad_range == 0 && self == 0 && dup == 0 && unsorted == 0 && worse == 0;
  printf(ok ? "PASS\n" : "FAIL\n");
  return ok ? 0 : 2;
}
