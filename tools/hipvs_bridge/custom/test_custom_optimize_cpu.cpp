// CPU-emulated test of seekdb_custom_cagra_graph (exact kNN -> CAGRA-style prune + reverse merge).
// build: g++ -O2 -std=c++17 -pthread -fopenmp -DKNN_SEL_THREADS=8 -Iemu test_custom_optimize_cpu.cpp -o /tmp/opt_emu
#include <hip/hip_runtime.h>
#include "../custom_knn.hip"
#include <cstdio>
#include <random>
#include <set>
#include <unordered_map>

int main(int argc, char** argv) {
  long n = argc > 1 ? atol(argv[1]) : 2500;
  int dim = argc > 2 ? atoi(argv[2]) : 16;
  int Kin = argc > 3 ? atoi(argv[3]) : 64;
  int Kout = argc > 4 ? atoi(argv[4]) : 32;
  std::vector<float> x((size_t)n * dim);
  std::mt19937 rng(5);
  std::normal_distribution<float> g(0.f, 1.f);
  for (auto& v : x) v = g(rng);
  std::vector<uint32_t> knn((size_t)n * Kin);
  if (seekdb_custom_knn_graph(x.data(), n, dim, Kin, knn.data())) { puts("knn fail"); return 1; }
  uint32_t* out = nullptr;
  int rc = seekdb_custom_cagra_graph(x.data(), n, dim, Kin, Kout, &out);
  printf("rc=%d n=%ld dim=%d Kin=%d Kout=%d\n", rc, n, dim, Kin, Kout);
  if (rc) return 1;
  // reference prune
  const int prot = Kout / 2, cap = Kout - prot;
  std::vector<uint32_t> pruned((size_t)n * Kout);
  for (long i = 0; i < n; i++) {
    std::unordered_map<uint32_t, int> rank;
    for (int a = 0; a < Kin; a++) rank[knn[i * Kin + a]] = a;
    std::vector<int> cnt(Kin, 0);
    for (int a = 0; a < Kin - 1; a++) {
      uint32_t D = knn[i * Kin + a];
      for (int j = 0; j < Kin; j++) {
        auto it = rank.find(knn[(size_t)D * Kin + j]);
        if (it != rank.end() && it->second > a) cnt[it->second]++;
      }
    }
    std::vector<std::pair<int, int>> key(Kin);
    for (int a = 0; a < Kin; a++) key[a] = {cnt[a], a};
    std::sort(key.begin(), key.end());
    for (int t = 0; t < Kout; t++) pruned[i * Kout + t] = knn[i * Kin + key[t].second];
  }
  std::vector<std::vector<uint32_t>> revset(n);
  for (long i = 0; i < n; i++)
    for (int t = 0; t < Kout; t++) revset[pruned[i * Kout + t]].push_back((uint32_t)i);
  long bad_prot = 0, bad_dup = 0, bad_self = 0, bad_range = 0, bad_src = 0, bad_cntA = 0, bad_cntB = 0, rows_trunc = 0;
  for (long i = 0; i < n; i++) {
    const uint32_t* o = out + i * Kout;
    std::set<uint32_t> seen, protset, unprot_ref;
    for (int t = 0; t < prot; t++) { protset.insert(pruned[i * Kout + t]); if (o[t] != pruned[i * Kout + t]) bad_prot++; }
    for (int t = prot; t < Kout; t++) unprot_ref.insert(pruned[i * Kout + t]);
    std::set<uint32_t> rs;
    for (uint32_t s : revset[i]) if (!protset.count(s)) rs.insert(s);
    int rev_origin = 0;
    for (int t = 0; t < Kout; t++) {
      uint32_t e = o[t];
      if (e >= (uint32_t)n) { bad_range++; continue; }
      if ((long)e == i) bad_self++;
      if (!seen.insert(e).second) bad_dup++;
      if (t >= prot) {
        bool isrev = rs.count(e) > 0;
        if (!isrev && !unprot_ref.count(e)) bad_src++;
        rev_origin += isrev;
      }
    }
    const bool full = revset[i].size() <= (size_t)Kout;
    if (full && rs.size() <= (size_t)cap) { if (rev_origin != (int)rs.size()) bad_cntA++; }
    else { if (rev_origin != cap) bad_cntB++; rows_trunc++; }
  }
  printf("bad_protected=%ld dup=%ld self=%ld range=%ld bad_source=%ld bad_count_all_rev=%ld bad_count_capped=%ld (capped rows=%ld)\n",
         bad_prot, bad_dup, bad_self, bad_range, bad_src, bad_cntA, bad_cntB, rows_trunc);
  bool ok = !(bad_prot || bad_dup || bad_self || bad_range || bad_src || bad_cntA || bad_cntB);
  puts(ok ? "PASS" : "FAIL");
  return ok ? 0 : 2;
}
