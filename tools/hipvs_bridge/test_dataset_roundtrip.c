/* [v5-c14] build -> full serialize -> deserialize -> get_dataset must return the original FP32 rows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "seekdb_cuvs_bridge.h"

int main(int argc, char **argv)
{
  long n = argc > 1 ? atol(argv[1]) : 20000;
  long dim = argc > 2 ? atol(argv[2]) : 256;
  float *b = (float *)malloc(sizeof(float) * n * dim);
  srand(1);
  for (long i = 0; i < n * dim; i++) b[i] = (float)rand() / RAND_MAX;
  void *h = seekdb_cuvs_build(b, n, dim);
  if (!h) { puts("FAIL build"); return 1; }
  if (seekdb_cuvs_serialize(h, "/tmp/c14_snap.bin")) { puts("FAIL serialize"); return 1; }
  seekdb_cuvs_free(h);
  void *h2 = seekdb_cuvs_deserialize("/tmp/c14_snap.bin", n, dim);
  if (!h2) { puts("FAIL deserialize"); return 1; }
  float *o = (float *)calloc((size_t)n * dim, sizeof(float));
  int rc = seekdb_cuvs_get_dataset(h2, o, n, dim);
  int cmp = memcmp(b, o, sizeof(float) * n * dim);
  unsigned ids[10];
  float d[10];
  int s = seekdb_cuvs_search(h2, b, 1, 10, ids, d);
  printf("get_dataset rc=%d memcmp=%d search rc=%d first=%u (expect 0)\n", rc, cmp, s, ids[0]);
  seekdb_cuvs_free(h2);
  return (rc == 0 && cmp == 0 && s == 0) ? 0 : 1;
}
