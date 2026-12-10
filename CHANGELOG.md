# Changelog

格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，
版本号遵循 [Semantic Versioning](https://semver.org/lang/zh-CN/)。

## [Unreleased]

### Added

- **许可证：Apache-2.0**（2026-12-09）。不含 LLVM exception —— 本仓不链、不派生 LLVM 代码，
  那条例外在这里没有适用场景（与 `hacc` 的 `Apache-2.0 WITH LLVM-exception` 的差异已写进 README）。
- **工程骨架（2026-12-09）**：CMake + CTest、`.clang-format` / `.clang-tidy`、lizard CCN 门禁、
  pre-commit、Markdown 行宽检查；所有入口收敛到 `make check`。
- **`ctxas check <file.ptx>` 的最小可用实现**：token 流（跨行安全，PTX 的函数名与 `call` 目标都可能换行）
  + 两条规则：
  - **R1**：`.extern .func` 声明了、被 `call` 调用、但没有定义 → 报错（hacc 历史上最贵的一类假绿）；
  - **R2**：`.target` 与 `--arch=` 不一致、或缺少 `.target` → 报错。
- **测试 9 条**：4 个单元（tokenizer / 两条规则 / 版本注入）+ 5 个 CLI 集成。
  正例用 **hacc 真实产物快照**（`tests/cases/hacc_device_call.ptx`），负例为人工注入并在文件头注明期望。

### Notes

- **反向验证**（AGENTS 纪律 ②）：R1 拿掉「跳过紧邻 `.func`」→ 单元与 CLI 双红；
  R2 把架构比较改成恒假 → 同样双红；恢复后全绿。
- 实现过程中 **R1 有真 bug**：第一版把 `.extern .func` 里的 `.func` 在下一轮当成定义，
  于是「只有声明没有定义」的负例被自己的声明洗白 —— 由负例抓出，已修并写进注释。

### Fixed

### Removed
