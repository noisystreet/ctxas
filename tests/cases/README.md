# 测试用例（PTX）

两条纪律（见 `../AGENTS.md` 验证纪律 ③）：

1. **正例必须是 hacc 的真实产物快照**，不许手写「理想 PTX」——手写样例测的是我们的想象。
2. **负例只能是人工注入**——真实产物里不会带缺陷（否则就是 hacc 的 bug 了）。
   每个负例文件头都写明「注入的是什么缺陷、期望几条诊断、指向哪一行」。

| 文件 | 来源 | 用途 |
| --- | --- | --- |
| `hacc_device_call.ptx` | **hacc 真实产物**：`hacc/build/tests/e2e_device_call.ptx`（`md5 8ef4e68…`，逐字节相同） | 正例：`call.uni` 目标都有定义 → 不得误报；`--arch=sm_89` 时用它当 R2 负例 |
| `extern_undefined.ptx` | 人工注入 | R1 负例：`.extern .func` 未定义却被调用 |
| `unknown_mnemonic.ptx` | 人工注入（基底同上） | R3 负例：`shl.b32` → `shll.b32`，期望 1 条「未知指令 shll」 |
| `gate_too_low.ptx` | 人工注入（基底 `hacc/build/tests/e2e_cp_async.ptx`） | R5 负例：`.target sm_80` → `sm_75`，期望 5 条「需要 .target sm_80 或更高」 |

## 刷新正例的方法

```bash
cd ../hacc
make build            # 需要 EDG + LLVM
# 重新生成后拷回，并在本表更新 md5
md5sum build/tests/e2e_device_call.ptx
cp build/tests/e2e_device_call.ptx ../ctxas/tests/cases/hacc_device_call.ptx
```

> 拷过来之后**不要手改**：一旦手改，它就既不是「真实产物」也不是「明确标注的注入」，
> 是最难排查的那一类测试资产。
