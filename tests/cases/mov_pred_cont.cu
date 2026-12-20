// `mov.pred` 的 e2e 容器：与默认容器**同签名** `k(unsigned long long o, unsigned n)`，
// 只是体内指令更多 —— `min_mov_pred.ptx` 要 17 条槽，默认容器只有 16 条
// （`u32_e2e.py` 会报「指令数 17 超过容器的 16 条」）。
//
// 体只负责撑出足够的 `.text.k` 槽位；真跑的是 `min_mov_pred.ptx` 编出来的 SASS
// （`rebuild-cubin --text` 换掉整个 `.text.k`）。
//
// 用法：`CTXAS_E2E_CONTAINER=<本文件> python3 tests/scripts/u32_e2e.py ...`
extern "C" __global__ void k(unsigned long long o, unsigned n)
{
    unsigned s = n;
    s = s * 3u + 1u;
    s ^= 0x5a5a5a5au;
    s += (s >> 7);
    s = (s << 3) | (s >> 29);
    s = s * 2654435761u;
    s ^= s >> 13;
    ((unsigned*)o)[0] = s;
}
