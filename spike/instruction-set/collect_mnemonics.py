#!/usr/bin/env python3
"""统计 hacc 产物里的 PTX 助记符 —— R3（未知指令名）规则表的证据来源。

用法：

    python3 collect_mnemonics.py <ptx 文件或目录> [...]

只做一件事：从真实 PTX 里抽出**基础助记符**（`ld.global.nc.f32` 的基础名是 `ld`），
按出现次数聚合。白名单只能来自这里 —— 猜一份清单出去就是把 hacc 的正常产物误杀。

**按 `;` 切语句，不按行**。hacc 的产物里确实有这两种形态，按行都统计错：

    trap; exit;                       <- 一行两条指令
    call.uni (retval0),               <- 一条指令跨四行，中间几行不是指令
    forward_use,
    (
    param0

不统计的东西（都不是「指令」）：

  * 伪指令 / 声明：行首是 `.`（`.version` / `.target` / `.reg` / `.param` / `.loc` …）
  * 标签前缀：`$L__BB0_1:`（剥掉后**继续**看同一语句后面的指令）
  * 独立的块花括号行：`{` / `}`
  * 注释：`//` 之后
"""
from __future__ import annotations

import collections
import sys
from pathlib import Path


def strip_comment(line: str) -> str:
    cut = line.find("//")
    return line if cut < 0 else line[:cut]


def mnemonic_of(text: str) -> str | None:
    """一条语句 -> 基础助记符；不是指令则返回 None。"""
    body = text.strip()
    if not body:
        return None
    # 谓词前缀：`@%p1 bra ...` / `@!%p2 bra ...`（PTX 里紧贴，不隔空格）
    if body.startswith("@"):
        parts = body.split(None, 1)
        if len(parts) < 2:
            return None
        body = parts[1].strip()
    if not body or body.startswith((".", "$", "{", "}")):
        return None
    head = body.split(None, 1)[0]
    if head.endswith(":") or not head[:1].isalpha():
        return None
    return head


def statement_mnemonic(text: str) -> str | None:
    """语句 -> 助记符。开头的标签要剥掉：`$L__BB0_1: trap` 的指令是 `trap`。"""
    body = " ".join(text.split())
    while body:
        head = body.split(None, 1)[0]
        if head.endswith(":"):
            body = body[len(head) :].strip()
            continue
        return mnemonic_of(body)
    return None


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

    counts: collections.Counter[str] = collections.Counter()
    examples: dict[str, set[str]] = collections.defaultdict(set)

    def record(full: str) -> None:
        base = full.split(".", 1)[0]
        counts[base] += 1
        if len(examples[base]) < 4:
            examples[base].add(full)

    for path in files:
        pending = ""  # 跨行语句的累积（hacc 的 `call.uni (retval0),` 就是这种）
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            text = strip_comment(line)
            stripped = text.strip()
            if not stripped:
                continue
            if stripped in ("{", "}"):
                pending = ""
                continue
            if stripped.startswith("."):
                # 伪指令 / 声明：整行丢弃。它跨行时的续行（`.param ...`）也不是指令。
                pending = ""
                continue
            parts = text.split(";")
            last = len(parts) - 1
            for idx, part in enumerate(parts):
                pending = (pending + " " + part).strip()
                if idx < last:  # 这一段到 `;` 结束，是一条完整语句
                    full = statement_mnemonic(pending)
                    if full is not None:
                        record(full)
                    pending = ""
            if not parts[last].strip():
                pending = ""

    print(f"# 语料：{len(files)} 个 .ptx")
    print(f"# 基础助记符：{len(counts)} 种\n")
    print(f"{'助记符':<10} {'次数':>7}  全名示例")
    for base, count in sorted(counts.items(), key=lambda kv: (-kv[1], kv[0])):
        shown = " / ".join(sorted(examples[base]))
        print(f"{base:<10} {count:>7}  {shown}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
