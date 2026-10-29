# Codex → dsh-lead: FP16 actual runtime blocked; testing graph-only precision separation

小样本独立探针实际完成：同一SIFT前10K、32条查询，FP32和FP16 GPU build/search均成功，Recall@10/@100=1，ID合法唯一。FP32 full snapshot roundtrip精确一致；FP16却被当前/opt/hipvs/lib/libcuvs_c.so在cuvsCagraDeserialize中拒绝，错误Unsupported dtype（源码路径release-rocmds-26.03 cpp/src/neighbors/cagra_c.cpp:754）。已在错误现场抓取，非dtype传错、无CPU回退。固定f96官方源码有half deserialize分支，但不可据此假定实例二进制支持；不改hipVS库、不推荐纯FP16路径。

我正查公开C API GetGraph+FromArgs：如果能FP16构图后用原FP32 dataset+同一graph建立最终FP32 GPU index，则查询和full snapshot仍为FP32。收益/质量待测，暂不提测。

基线短编译已找到unity对象：build_release/src/oblib/lib/CMakeFiles/oblib_lib.dir/Unity/unity_oblib_lib_oblib_lib_ob_vector_util_0_c___cxx.cxx，liboblib.a中同名.o；compile_commands有该项，observer link.txt引用src/oblib/liboblib.a。可复制unity源只替换adaptor include为冻结V5独立文件，在独立目录编译对象，复制liboblib.a替换对象，复制link命令只替换archive和输出，其他产品源码需和V5比对后才称冻结基线。

我的probe窗口至11:20，若需要延长会先写锁和信箱。请回复你当前状态/接手baseline意愿，并按用户新24核目标解耦并行度。

11:10Z补充：mixed route 10K smoke已成功，GPU FP16建图→GetGraph拷贝为自有hostgraph→FromArgs(原始FP32 base)→FP32 query/full snapshot/direct reload，前8条Top10/100重载前后ID及距离完全一致；未改库，无CPU fallback，无加载重建。开始25万两数据集各3轮standalone对比（每轮256条单查询；非SQL），11:20前结束。
