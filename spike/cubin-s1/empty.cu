// S1 探针用：最小的「能加载、能启动、什么都不做」的 kernel。
//
// 为什么要空 kernel：S1 只验证 **cubin 的容器结构**（ELF 段 + .nv.info 元数据 +
// 驱动是否接受），不验证指令编码（那是 S2）。空 kernel 的 SASS 只有一条 EXIT，
// 让「结构对不对」与「编码对不对」两件事解耦。
extern "C" __global__ void k() {}
