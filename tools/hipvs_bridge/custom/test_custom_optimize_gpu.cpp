// GPU timing + sanity check of seekdb_custom_cagra_graph (exact kNN + CAGRA-style optimize).
// build: hipcc -x hip -O3 --offload-arch=gfx1100 -fopenmp test_custom_optimize_gpu.cpp ../custom_knn.hip -o opt_gpu
// usage: opt_gpu <base.f32> <n> <dim> <Kin> <Kout>
#include <hip/hip_runtime.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <vector>

extern "C" int seekdb_custom_cagra_graph(const float* d_x, long n, int dim, int Kin, int Kout, uint32_t** d_out);
extern "C" void seekdb_custom_free_dev(void* p);

int main(int argc, char** argv) {
  if (argc < 6) { fprintf(stderr, "usage: opt_gpu base.f32 n dim Kin Kout\n"); return 1; }
  long n = atol(argv[2]);
  int dim = atoi(argv[3]), Kin = atoi(argv[4]), Kout = atoi(argv[5]);
  std::vector<float> x((size_t)n * dim);
  FILE* f = fopen(argv[1], "rb");
  if (!f || fread(x.data(), sizeof(float), x.size(), f) != x.size()) { fprintf(stderr, "read fail\n"); return 1; }
  fclose(f);
  float* dx = nullptr;
  (void)hipMalloc(&dx, x.size() * sizeof(float));
  (void)hipMemcpy(dx, x.data(), x.size() * sizeof(float), hipMemcpyHostToDevice);
  size_t fr0 = 0, tot = 0; (void)hipMemGetInfo(&fr0, &tot);
  for (int rep = 0; rep < 2; rep++) {
    uint32_t* dg = nullptr;
    auto t0 = std::chrono::steady_clock::now();
    int rc = seekdb_custom_cagra_graph(dx, n, dim, Kin, Kout, &dg);
    auto t1 = std::chrono::steady_clock::now();
    printf("run%d rc=%d total=%.1f ms\n", rep, rc, std::chrono::duration<double, std::milli>(t1 - t0).count());
    if (rc) return 1;
    if (rep == 1) {
      std::vector<uint32_t> g((size_t)n * Kout);
      (void)hipMemcpy(g.data(), dg, g.size() * sizeof(uint32_t), hipMemcpyDeviceToHost);
      long bad = 0, selfc = 0, dup = 0;
      for (long i = 0; i < n; i++) {
        std::set<uint32_t> s;
        for (int t = 0; t < Kout; t++) {
          uint32_t e = g[(size_t)i * Kout + t];
          if (e >= (uint32_t)n) bad++;
          else { if ((long)e == i) selfc++; if (!s.insert(e).second) dup++; }
        }
      }
      printf("graph check: out_of_range=%ld self=%ld dup=%ld (all expected 0)\n", bad, selfc, dup);
    }
    seekdb_custom_free_dev(dg);
  }
  return 0;
}
