#!/usr/bin/env python3
"""统计 hacc 产物里每条指令的**操作数个数** —— R4（操作数个数/类型）规则表的证据来源。

用法：

    python3 collect_arity.py <ptx 文件或目录> [...]

为什么要有它：R4 的表不能凭记忆写。凭记忆写一份 `bar.red` 三操作数、
装进规则里，就会把 hacc 的正常产物误杀（`bar.red.popc.u32 %r1, 0, 256, %r2`
其实是 **4** 个操作数）。所以先把全语料的「全名 → 操作数个数」分布量出来，
**只收不变的那部分**进签名表。

关键实现细节（都是踩出来的）：

  * 按 `;` 切语句，不按行（`trap; exit;` 一行两条；`call.uni (retval0),` 跨四行）。
  * 操作数按**顶层逗号**切：`{...}` / `[...]` / `(...)` 里的逗号不是分隔符
    （`ld.global.v4.u32 {%r1, %r2, %r3, %r4}, [%rd1];` 是 **2** 个操作数，不是 5）。
  * 谓词前缀 `@%p1` / `@!%p2` 不是操作数。
  * 声明与伪指令（行首 `.`）不算指令。
"""
from __future__ import annotations

import collections
import sys
from pathlib import Path

OPEN = "{(["
CLOSE = "})]"


def strip_comment(line: str) -> str:
    cut = line.find("//")
    return line if cut < 0 else line[:cut]


def statement_head_and_rest(text: str) -> tuple[str, str] | None:
    """一条完整语句 -> (全名, 操作数原文)。不是指令返回 None。"""
    body = " ".join(text.split())
    if not body:
        return None
    while body:
        head = body.split(None, 1)[0]
        if head.endswith(":"):  # 标签前缀：剥掉继续看同一语句
            body = body[len(head) :].strip()
            continue
        break
    if not body:
        return None
    if body.startswith("@"):  # 谓词前缀
        parts = body.split(None, 1)
        if len(parts) < 2:
            return None
        body = parts[1].strip()
    if not body or body.startswith((".", "$", "{", "}")):
        return None
    parts = body.split(None, 1)
    name = parts[0]
    if name.endswith(":") or not name[:1].isalpha():
        return None
    return name, (parts[1].strip() if len(parts) > 1 else "")


def split_operands(rest: str) -> list[str]:
    """按顶层逗号切操作数；`{}` / `[]` / `()` 里的逗号不是分隔符。"""
    out: list[str] = []
    depth = 0
    cur = ""
    for ch in rest:
        if ch in OPEN:
            depth += 1
        elif ch in CLOSE:
            depth = max(0, depth - 1)
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
            continue
        cur += ch
    tail = cur.strip()
    if tail:
        out.append(tail)
    return out


def main(argv: list[str]) -> int:
    roots = argv[1:] or ["."]
    files: list[Path] = []
    for root in roots:
        path = Path(root)
        if path.is_dir():
            files.extend(sorted(path.rglob("*.ptx")))
        elif path.is_file():
            files.append(path)
    if not files:
        print("没找到 .ptx", file=sys.stderr)
        return 2

    arity: dict[str, collections.Counter[int]] = collections.defaultdict(collections.Counter)
    example: dict[tuple[str, int], str] = {}

    for path in files:
        pending = ""
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            text = strip_comment(line)
            stripped = text.strip()
            if not stripped or stripped in ("{", "}"):
                pending = ""
                continue
            if stripped.startswith("."):  # 伪指令 / 声明（到 `;` 为止都是它的操作数）
                pending = ""
                continue
            chunks = text.split(";")
            last = len(chunks) - 1
            for idx, chunk in enumerate(chunks):
                pending = (pending + " " + chunk).strip()
                if idx < last:
                    parsed = statement_head_and_rest(pending)
                    if parsed is not None:
                        name, rest = parsed
                        n = len(split_operands(rest))
                        arity[name][n] += 1
                        example.setdefault((name, n), f"{path.name}: {name} {rest}".strip())
                    pending = ""
            if not chunks[last].strip():
                pending = ""

    print(f"# 语料：{len(files)} 个 .ptx")
    print(f"# 不同全名：{len(arity)} 种\n")
    print(f"{'全名':<44} {'操作数个数':>10}  {'次数':>6}  例")
    for name in sorted(arity, key=lambda k: (-sum(arity[k].values()), k)):
        for n, count in sorted(arity[name].items()):
            print(f"{name:<44} {n:>10}  {count:>6}  {example[(name, n)][:70]}")
    print("\n## 操作数个数**不唯一**的全名（不能进固定 arity 表）\n")
    for name in sorted(arity):
        if len(arity[name]) > 1:
            detail = " / ".join(f"{n}×{c}" for n, c in sorted(arity[name].items()))
            print(f"- {name}: {detail}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
