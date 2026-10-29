// CPU model of the sampled-threshold top-K selection planned for the GPU exact-kNN graph builder.
// For R random rows: full L2 distance row, tau = m-th smallest of every s-th distance, count c = #(d <= tau).
// Reports how often c < K (fallback needed) or c > CAP (candidate buffer overflow).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
int main(int argc, char** argv) {
  if (argc < 7) { fprintf(stderr, "usage: file n dim K R stride [m...]\n"); return 1; }
  const char* path = argv[1];
  long n = atol(argv[2]), dim = atol(argv[3]);
  int K = atoi(argv[4]), R = atoi(argv[5]), stride = atoi(argv[6]);
  std::vector<float> x((size_t)n * dim);
  FILE* f = fopen(path, "rb");
  if (!f || fread(x.data(), sizeof(float), x.size(), f) != x.size()) { fprintf(stderr, "read fail\n"); return 1; }
  fclose(f);
  std::vector<float> nrm(n);
  for (long i = 0; i < n; i++) { double s = 0; for (long k = 0; k < dim; k++) s += (double)x[i*dim+k]*x[i*dim+k]; nrm[i] = (float)s; }
  std::mt19937 rng(7);
  std::vector<long> rows(R);
  for (auto& r : rows) r = rng() % n;
  for (int ai = 7; ai < argc; ai++) {
    int m = atoi(argv[ai]);
    long under = 0, over2k = 0, over4k = 0; long minc = 1 << 30, maxc = 0; double sumc = 0;
    #pragma omp parallel for reduction(+:under,over2k,over4k,sumc) reduction(min:minc) reduction(max:maxc) schedule(dynamic)
    for (int ri = 0; ri < R; ri++) {
      long i = rows[ri];
      std::vector<float> d(n), samp;
      for (long j = 0; j < n; j++) {
        float dot = 0;
        const float* a = &x[i*dim]; const float* b = &x[j*dim];
        for (long k = 0; k < dim; k++) dot += a[k]*b[k];
        d[j] = nrm[i] + nrm[j] - 2*dot;
      }
      d[i] = 1e30f;
      for (long j = 0; j < n; j += stride) samp.push_back(d[j]);
      std::nth_element(samp.begin(), samp.begin() + std::min<size_t>(m, samp.size()-1), samp.end());
      float tau = samp[std::min<size_t>(m, samp.size()-1)];
      long c = 0; for (long j = 0; j < n; j++) c += d[j] <= tau;
      if (c < K) under++;
      if (c > 2048) over2k++;
      if (c > 4096) over4k++;
      sumc += c; minc = std::min(minc, c); maxc = std::max(maxc, c);
    }
    printf("stride=%d m=%d K=%d rows=%d  c: min=%ld mean=%.0f max=%ld  under_K=%ld over2048=%ld over4096=%ld\n",
           stride, m, K, R, minc, sumc / R, maxc, under, over2k, over4k);
  }
  return 0;
}
