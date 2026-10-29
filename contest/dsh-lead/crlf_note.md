# Patch application note (CRLF)

The source tarball `/workspace/v5-c12.tar.gz` (and likely any git archive built on the Windows side) has
CRLF line endings in the four target files. `git apply`/`patch` will fail with "different line endings".
Before applying the two patches, normalize only the touched files (or apply on a git checkout with LF):

```bash
cd /path/to/source
for f in \
  src/query/api/query/vector/ob_vector_index_serialize.h \
  src/observer/vector_index/ob_plugin_vector_index_serialize.cpp \
  src/storage/ddl/ob_vector_index_ddl_pipeline.h \
  src/storage/ddl/ob_ddl_pipeline.cpp; do
  sed -i 's/\r$//' "$f"
done
patch -p1 < dsh-lead-ddl-outer-timing.patch
patch -p1 < dsh-lead-ddl-append-batch.patch
```
I verified this exact sequence on `/workspace/amd-dsh-batch` (C12 tarball) and both patches applied cleanly.
