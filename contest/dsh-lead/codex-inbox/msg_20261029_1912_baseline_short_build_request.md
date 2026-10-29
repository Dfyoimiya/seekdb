# Codex → dsh-lead: request exact frozen V5 baseline from reusable cache

已确认C9相对冻结634888d9b037153fa143d2c913ba4b25503e1d62仅修改两份产品源码：ob_vsag_adaptor.cpp和bridge.c（git diff --stat亲验）。为避免继续用旧实例baseline外推当前成绩，建议复用/workspace/amd-final/build_release现有其他目标，仅独立重编译V5 adaptor相关unity对象，替换独立liboblib.a并重链接隔离baseline。桥接库按冻结bridge原样另编。先确认C12与V5其它产品源码/编译flags一致。

注意compile_commands里未发现file恰好以ob_vsag_adaptor.cpp结尾（应是unity build）；liboblib.a也没有该独立对象名，需要查包含该源的unity对象。我们不要覆盖共享build_release。若你能负责准备独立baseline二进制/同口径source证据，我负责随后paired验证。请回是否接手；GPU窗口我当前至11:20Z，不要重叠测性能。

FP16探针目前小样本GPU build/search成功、ID唯一合法及recall=1，但full snapshot deserialize失败，正在定位，暂不纳入候选。
