# Contributing

感谢参与 `ctxas`。本仓是 PTX 工具链（PTX 校验 / 将来产出 cubin），体量小但门禁严。

## 环境与初始化

```bash
# 依赖：C++20 编译器、CMake >= 3.15、python3
# 可选：clang-format（格式化）、lizard（CCN 门禁）、clang-tidy（lint）、pre-commit

make check                 # 提交前必跑：fmt-check + ccn + docs-check + build + test
make test                  # 只跑测试
make lint                  # clang-tidy（未安装时跳过）

# 启用提交钩子（与 CI 同一套入口）
pre-commit install
```

**不需要** NVIDIA 驱动或 CUDA toolkit 就能构建/测试本体——这正是本项目的目标之一。

## 开发流程

1. 从 `main` 切短分支。
2. 行为变更必须带测试：**正例用 hacc 真实产物快照，负例人工注入并写明期望**（见 `tests/cases/README.md`）。
3. 新增规则要在 `docs/rules.md` 登记：触发条件 + 正/负用例 + 反向验证记录。
4. 提交前跑 `make check`；报错就改代码，不要绕过门禁（`whitelizard` 之类的豁免清单在本仓不设）。
5. PR 写清动机、方案摘要、测试计划。

## 提交与 PR

- Conventional Commits（`feat(ptx): …` / `fix(elf): …` / `docs(plan): …`），正文中文。
- 小而聚焦；大改拆分。
- 用户可见变更同步 `CHANGELOG.md`。
- **不要提交**：密钥、真实凭据、机器相关绝对路径、构建产物（`build/`）。

## 设计边界（别越界）

- 只吃文本 PTX；**不链 EDG / LLVM / coolrt**。
- 不承诺通用 PTX，只支持 hacc 产出的子集；子集外要**明确报错**而不是猜。
- 不伪造 ptxas：`.note.nv.tkinfo` 里署名 `ctxas`。
- 结论性内容（驱动行为、SASS 编码）必须能指到 `spike/` 的实测输出。

详见 [AGENTS.md](AGENTS.md) 与 [docs/plan.md](docs/plan.md)。

## 许可证

本项目使用 **Apache-2.0**（见 [LICENSE](LICENSE)）。提交贡献即表示同意以该许可证分发。

## 安全

不要在公开 issue 里报告漏洞，按 [SECURITY.md](SECURITY.md) 私下上报。
