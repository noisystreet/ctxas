# BAR.SYNC 的字段定位（`bar.sync N` → `BAR.SYNC.DEFER_BLOCKING N`）

`lower` 的 shared 链上下一个阻塞是 `bar.sync 0`（4 个 hacc 产物）。

## 跑法

```bash
python3 gen_bar.py        # ptxas 汇编 bar.sync 0/1/2，nvdisasm 打印真字节
```

## 结论（实测，sm_80）

```
bar.sync 0 → BAR.SYNC.DEFER_BLOCKING 0x0   0x0000000000007b1d 0x000fec0000010000
bar.sync 1 → BAR.SYNC.DEFER_BLOCKING 0x1   0x0040000000007b1d 0x000fec0000010000
bar.sync 2 → BAR.SYNC.DEFER_BLOCKING 0x2   0x0080000000007b1d 0x000fec0000010000
```

| 字段 | 值 |
| --- | --- |
| opcode（w0 bit 0..15） | **`0x7b1d`** |
| barrier 编号 | **w1 bit 22**（`n << 22`） |
| w0 / w2 | `0x00007b1d` / `0x00010000` |
| w3 | `0x000fec00`（调度字，统一填 `kControlWord`） |

**验证**（改字节 → nvdisasm 判定）：把 w1 的 bit22 置 1 → `BAR.SYNC.DEFER_BLOCKING 0x1` ✓

## 未验项

- `bar.sync N, M`（带线程数的形态）—— hacc 产物里只有 `bar.sync 0`（无第二操作数）
- `bar.red` / `bar.arrive` 等变体
