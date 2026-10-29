#pragma once
#ifdef __cplusplus
extern "C" {
#endif
/* Returns an owned device graph after stream synchronization. The caller must
 * keep it alive while CAGRA holds its non-owning view and free it after index destruction.
 * On failure, *owned_graph is null and no device allocation escapes. */
int seekdb_cuvs_gpu_graph_build(const unsigned* host_graph, long n, long degree,
                               void* stream, unsigned** owned_graph);
void seekdb_cuvs_gpu_graph_free(unsigned* graph);
#ifdef __cplusplus
}
#endif
