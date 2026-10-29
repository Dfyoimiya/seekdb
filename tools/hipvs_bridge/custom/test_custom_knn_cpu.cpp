// CPU-emulated correctness test for custom_knn.hip against brute-force exact kNN.
// build: g++ -O2 -std=c++17 -pthread -fopenmp -Iemu test_custom_knn_cpu.cpp -o /tmp/knn_emu
#include <hip/hip_runtime.h>
#include "../custom_knn.hip"
#include <cstdio>
#include <random>
#include <set>

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : nullptr;
  long n = argc > 2 ? atol(argv[2]) : 3000;
  int dim = argc > 3 ? atoi(argv[3]) : 32;
  int K = argc > 4 ? atoi(argv[4]) : 64;
  int check_rows = argc > 5 ? atoi(argv[5]) : 300;
  std::vector<float> x((size_t)n * dim);
  if (path && strcmp(path, "random") != 0 && strcmp(path, "dup") != 0) {
    FILE* f = fopen(path, "rb");
    if (!f || fread(x.data(), sizeof(float), x.size(), f) != x.size()) { fprintf(stderr, "read fail\n"); return 1; }
    fclose(f);
  } else {
    std::mt19937 rng(3);
    std::normal_distribution<float> g(0.f, 1.f);
    for (auto& v : x) v = g(rng);
    if (path && strcmp(path, "dup") == 0) {  // heavy exact duplicates: only 40 distinct vectors
      for (long i = 40; i < n; i++) memcpy(&x[(size_t)i * dim], &x[(size_t)(i % 40) * dim], sizeof(float) * dim);
    }
  }
  std::vector<uint32_t> graph((size_t)n * K, 0xdeadbeef);
  int rc = seekdb_custom_knn_graph(x.data(), n, dim, K, graph.data());
  printf("rc=%d n=%ld dim=%d K=%d\n", rc, n, dim, K);
  if (rc) return 1;
  std::mt19937 rng(11);
  long bad_range = 0, self = 0, dup = 0, unsorted = 0, missing = 0, total = 0;
  #pragma omp parallel for reduction(+:bad_range,self,dup,unsorted,missing,total)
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
      if (dd > kth * (1 + 1e-4) + 1e-6) missing++;   // returned neighbour farther than the exact K-th
      total++;
    }
  }
  printf("checked rows=%d entries=%ld bad_range=%ld self=%ld dup=%ld unsorted=%ld worse_than_kth=%ld\n",
         check_rows, total, bad_range, self, dup, unsorted, missing);
  bool ok = bad_range == 0 && self == 0 && dup == 0 && unsorted == 0 && missing == 0;
  printf(ok ? "PASS\n" : "FAIL\n");
  return ok ? 0 : 2;
}
