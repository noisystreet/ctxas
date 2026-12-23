#!/usr/bin/env python3
"""`lower` 的**全部**指令缺口（不只是第一条）：逐产物把每条不支持的语句都扫出来。

**为什么要它**：`lower_coverage.py` 只看**第一条**错误 —— 那能回答「几个产物能编过」，
但答不了「一共有多少种形态没做」。做一条指令往往只是把阻塞**下移**到下一层，
所以需要一份「每个产物到底缺哪些」的清单（`docs/instruction-gaps.md` 就是它产出的）。

**怎么扫出全部**：把产物复制到临时文件，逐条把「报错那一行所在的**整条语句**」替换成
`bar.sync 0;`（保持行数，行号不变），再跑 `ctxas lower`，直到编过为止 —— 沿途每条报错都记下来。
⚠️ 替换可能引出**级联**报错（例如 `%rs` 16 位寄存器后面的语句会变成「未声明的虚拟寄存器」）：
清单里标了「级联」的那些**不是独立的缺口**，修掉前置就消失。

用法：
    lower_gaps.py <ctxas> [--root DIR] [--top K] [--json OUT]

    <ctxas>      ctxas 可执行文件
    --root DIR   hacc 产物目录（默认 ../hacc/build，相对本仓根）
    --top K      打印前 K 类（默认 60）
    --json OUT   同时把分类结果写成 JSON（给下游脚本用）

**不是门禁**（没注册 ctest）：它的数字每落地一条指令都会变，门禁由
`lower_coverage.py --baseline N` 承担。本脚本只用来「看缺口」。
"""
from __future__ import annotations

import argparse
import collections
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

LINE_RE = re.compile(r"第 (\d+) 行")
DIAG_RE = re.compile(r"：(.+)$")

# 替换语句时最多往后找几行才算「同一条语句」的结束（跨行的 `call.uni` 之类）。
SPAN_LIMIT = 12


def iname(head: str) -> str:
    """语句头 → 指令全名（`@%p7 bra …` → `bra`）。"""
    parts = head.split()
    if not parts:
        return ""
    return parts[1] if parts[0].startswith("@") and len(parts) > 1 else parts[0]


def classify(head: str, body: str) -> str:
    """一条报错 → 缺口类别（按**根因**归，不按文案原样）。"""
    n = iname(head)
    if "`vprintf`" in body:
        return "结构性｜device call ABI：外部函数（vprintf）"
    if "没有 `st.param` 赋值" in body:
        return "结构性｜device call ABI：递归 / shapes（实参没 st.param）"
    if "不是合法的谓词" in body:
        return "结构性｜内联汇编块 `{ … }`（bar.red 三条内建）"
    if "未声明的虚拟寄存器" in body or "谓词声明了但没用到" in body:
        return "结构性｜16 位寄存器 `%rs<N>`（`.reg .b16`）未登记（级联）"
    if "mov 的立即数不是数字" in body:
        return "结构性｜动态 shared（`.extern .shared`）" if "s_dyn" in body \
            else "结构性｜全局符号做地址（→ cubin c[0x4]）"
    if "未知参数" in body:
        if "c_scale" in body:
            return "结构性｜`.const` 符号做地址（→ cubin）"
        # `[retval0]` / callee 前缀寄存器没被 ABI 预处理改写（device call 的 callseq）。
        if "retval0" in body or "_rd" in body:
            return "结构性｜device call ABI：callseq 没被改写（retval0 / callee 前缀寄存器）"
        return "结构性｜泛型 `ld`（没写地址空间）"
    if "不是合法的虚拟寄存器" in body:
        if n.startswith("mad."):
            return "指令｜mad.lo.s32 的「两个立即数」形态"
        return "结构性｜`%SP`（栈指针的另一种名字）" if "%SP" in body \
            else "结构性｜全局符号做地址（→ cubin c[0x4]）"
    for prefix, label in (
        ("wmma.", "指令｜wmma（load / store / mma）"),
        ("atom.", "指令｜atom.*（inc/dec/add/or/and/xor/cas/exch/max/min）"),
        ("cp.async", "指令｜cp.async（ca / cg / commit_group / wait_group）"),
        ("shfl.", "指令｜shfl.sync（down / up / idx / bfly）"),
        ("vote.", "指令｜vote.sync（ballot / any / all）"),
        ("membar", "指令｜membar.gl / cta / sys"),
        ("ld.shared", "指令｜ld.shared.f32 / v4.f32（只做了 u32）"),
        ("st.shared", "指令｜st.shared.u16 / b16 / f32（只做了 u32）"),
        ("ld.global.nc", "指令｜ld.global.nc.u32 / f32"),
        ("ld.global", "指令｜ld.global.u64 / u16 / f64"),
        ("ld.local", "指令｜ld.local.s8 / u8"),
        ("st.local", "指令｜st.local.u8 / b16"),
        ("cvt.", "指令｜cvt（f16 / 16 位 / u64 截断）"),
        ("selp.", "指令｜selp.s32 / u16"),
        ("shl.", "指令｜shl.b64 / b16"),
        ("mov.f32", "指令｜mov.f32（立即数 / 寄存器）"),
        ("mul.rn.f32", "指令｜mul.rn.f32 的立即数源"),
        ("mul.lo.s64", "指令｜mul.lo.s64"),
        ("neg.s32", "指令｜neg.s32"),
        ("not.", "指令｜not.b32 / not.pred"),
        ("popc", "指令｜popc.b32"),
        ("clz", "指令｜clz.b32"),
        ("brev", "指令｜brev.b32"),
        ("sqrt", "指令｜sqrt.rn.f32"),
        ("bar.warp", "指令｜bar.warp.sync"),
        ("trap", "指令｜trap"),
        ("lld.param", "指令｜lld.param.u64"),
        ("activemask", "指令｜activemask.b32"),
    ):
        if n.startswith(prefix):
            return label
    if n.startswith("setp."):
        return "指令｜setp.*.s64（立即数形态）" if "比较只做了" in body else "指令｜setp 16 位"
    if n.startswith("st.global.f64") or "位存储" in body:
        return "指令｜st.global.f64"
    if n == "call.uni" or n.startswith("st.param"):
        return "结构性｜device call ABI：外部函数（vprintf）"
    if n == "ld.param.s32":
        return "指令｜ld.param.s32（64 位目的）"
    if n == "and.b64":
        return "指令｜and/or/xor.b64"
    return "?? " + n + " | " + body[:60]


def sweep(ctxas: str, ptx: Path) -> list[tuple[int, str, str]]:
    """把一个产物里所有不支持的语句扫出来：[(行号, 语句头, 报错文案)]。"""
    lines = ptx.read_text(encoding="utf-8", errors="ignore").splitlines()
    found: list[tuple[int, str, str]] = []
    for _ in range(300):
        with tempfile.NamedTemporaryFile("w", suffix=".ptx", delete=False) as f:
            f.write("\n".join(lines) + "\n")
            tmp = f.name
        r = subprocess.run([ctxas, "lower", tmp], capture_output=True, text=True)
        os.unlink(tmp)
        if r.returncode == 0:
            break
        err = r.stderr.strip().splitlines()[0]
        body = DIAG_RE.search(err).group(1) if DIAG_RE.search(err) else err
        m = LINE_RE.search(err)
        if not m:
            found.append((0, "", body))
            break
        ln = int(m.group(1))
        found.append((ln, lines[ln - 1].strip(), body))
        # 把这一条语句（到 `;` 为止）换成 `bar.sync 0;`，其余行留空 —— 行号不许漂。
        i = ln - 1
        j = i
        while j < len(lines) and ";" not in lines[j] and j - i < SPAN_LIMIT:
            j += 1
        if j >= len(lines):
            j = i
        for k in range(i, j + 1):
            lines[k] = "bar.sync 0;" if k == i else ""
    return found


def main() -> int:
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("ctxas")
    ap.add_argument("--root", default=None)
    ap.add_argument("--top", type=int, default=60)
    ap.add_argument("--json", default=None)
    ap.add_argument("--exclude", default="",
                    help="逗号分隔的文件名 glob，扫描时剔掉（例：ctxas_negative_* —— hacc 的"
                         "负向测试产物，永远编不过，进了分母就是噪声）")
    args = ap.parse_args()

    ctxas = Path(args.ctxas)
    if not ctxas.exists():
        print(f"用法错误：找不到 ctxas 可执行文件 {ctxas}")
        return 2
    root = Path(args.root) if args.root else Path(__file__).resolve().parents[3] / "hacc" / "build"
    if not root.is_dir():
        print(f"SKIP: 找不到 hacc 产物目录 {root}")
        return 77

    ptxs = sorted(root.rglob("*.ptx"))
    kernels = [p for p in ptxs if ".entry" in p.read_text(encoding="utf-8", errors="ignore")]
    pats = [s.strip() for s in args.exclude.split(",") if s.strip()]
    if pats:
        import fnmatch
        skipped = [p for p in kernels if any(fnmatch.fnmatch(p.name, pat) for pat in pats)]
        kernels = [p for p in kernels if p not in skipped]
        print(f"已按 --exclude 剔掉 {len(skipped)} 个产物"
              f"（{'、'.join(p.name for p in skipped)}）\n")

    rows: dict[str, dict] = collections.defaultdict(
        lambda: {"files": set(), "n": 0, "first": 0, "ex": []})
    blocked = 0
    for ptx in kernels:
        trace = sweep(str(ctxas), ptx)
        if trace:
            blocked += 1
        for idx, (ln, head, body) in enumerate(trace):
            row = rows[classify(head, body)]
            row["files"].add(ptx.name)
            row["n"] += 1
            if idx == 0:
                row["first"] += 1
            if len(row["ex"]) < 2 and head:
                row["ex"].append(head.replace("\t", " ")[:70])

    ordered = sorted(rows.items(), key=lambda kv: (-len(kv[1]["files"]), -kv[1]["n"]))
    print(f"带 .entry 的产物 {len(kernels)}；有缺口 {blocked}；缺口类别 {len(ordered)}\n")
    print(f"{'产物':>4} {'处':>5} {'首错':>4}  类别 / 例子")
    for label, row in ordered[: args.top]:
        print(f"{len(row['files']):>4} {row['n']:>5} {row['first']:>4}  {label}")
        for e in row["ex"][:1]:
            print(f"{'':>16}例：{e}")

    if args.json:
        out = {label: {"files": len(row["files"]), "n": row["n"], "first": row["first"],
                       "file_names": sorted(row["files"]), "ex": row["ex"]}
               for label, row in ordered}
        Path(args.json).write_text(json.dumps(out, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"\n已写 {args.json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
