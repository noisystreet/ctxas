#!/usr/bin/env python3
"""`ctxas lower` 的真实产物覆盖率：能 lower 几个、卡在哪条错误上。

**为什么要有它**：TODO 里那套数字（13/99、头号阻塞 `mov.u64` 18 个…）此前是**手跑**出来的
shell 一行，没有脚本或测试盯着 —— 每做一个指令都得重敲一遍，而且「覆盖率涨没涨 /
有没有回归」无从核对。这个脚本把量法固化下来。

用法：
    lower_coverage.py <ctxas> [--root DIR] [--baseline N] [--top K]

    <ctxas>       ctxas 可执行文件
    --root DIR    hacc 产物目录（默认 ../hacc/build，相对本仓根）
    --baseline N  断言「能 lower 的个数 == N」；不等即退出码 1（回归保护）
    --top K       阻塞分布打印前 K 条（默认 12）

退出码：0 = 正常；1 = baseline 不符；2 = 用法错误；77 = 找不到产物目录（ctest SKIP）。
"""
from __future__ import annotations

import argparse
import collections
import re
import subprocess
from pathlib import Path

SKIP = 77

# 诊断形如 `ctxas: <file>: 第 22 行：不支持的语句：mov.u64`。
# 取「最后一个全角冒号之后」的那段当阻塞类别；把数字归一化，避免同类分散。
DIAG_RE = re.compile(r"：(.+)$")


def classify(stderr: str) -> str:
    """把第一条诊断归成一个类别串（去掉行号与具体寄存器名）。"""
    line = stderr.strip().splitlines()[0] if stderr.strip() else "(无输出)"
    m = DIAG_RE.search(line)
    body = m.group(1) if m else line
    body = re.sub(r"\d+", "N", body)
    body = re.sub(r"%\w+", "%r", body)
    return body.strip()


def main() -> int:
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("ctxas")
    ap.add_argument("--root", default=None)
    ap.add_argument("--baseline", type=int, default=None)
    ap.add_argument("--top", type=int, default=12)
    args = ap.parse_args()

    ctxas = Path(args.ctxas)
    if not ctxas.exists():
        print(f"用法错误：找不到 ctxas 可执行文件 {ctxas}")
        return 2

    root = Path(args.root) if args.root else Path(__file__).resolve().parents[3] / "hacc" / "build"
    if not root.is_dir():
        print(f"SKIP: 找不到 hacc 产物目录 {root}（先构建 hacc，或用 --root 指定）")
        return SKIP

    ptxs = sorted(root.rglob("*.ptx"))
    if not ptxs:
        print(f"SKIP: {root} 下没有 .ptx 产物")
        return SKIP

    # 有 13 个产物是 **spike 产物**（没有 `.entry`）—— `ctxas lower` 只做带 kernel 的 PTX，
    # 它们**永远过不了**。混在分母里会把覆盖率压得没意义（37/99 里有 13 个不可能项），
    # 所以剔出去单独报数。判据只看文本里有没有 `.entry`（与 `grep -l` 同款）。
    kernels = [p for p in ptxs if ".entry" in p.read_text(encoding="utf-8", errors="ignore")]
    non_kernel = len(ptxs) - len(kernels)

    ok = 0
    blockers: collections.Counter[str] = collections.Counter()
    failed: list[tuple[Path, str]] = []
    for ptx in kernels:
        r = subprocess.run([str(ctxas), "lower", str(ptx)],
                           capture_output=True, text=True)
        if r.returncode == 0:
            ok += 1
            continue
        why = classify(r.stderr)
        blockers[why] += 1
        failed.append((ptx, why))

    total = len(kernels)
    print(f"能 lower：{ok} / {total}（{ok * 100 // total}%）")
    print(f"卡住：{total - ok}")
    if non_kernel:
        print(f"（另有 {non_kernel} 个产物没有 .entry —— spike 产物，不计入分母）")
    if blockers:
        print(f"\n头号阻塞（前 {args.top} 条，按第一条错误归类）：")
        for why, n in blockers.most_common(args.top):
            print(f"  {n:>4}  {why}")

    if args.baseline is not None:
        if ok != args.baseline:
            print(f"\n❌ baseline 不符：期望 {args.baseline}，实际 {ok}")
            print("   覆盖率变了 —— 若是新指令落地，请同步 docs/TODO.md 与这里；")
            print("   若是回归，先查为什么掉下去。")
            return 1
        print(f"\n✅ baseline 相符：{ok}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
