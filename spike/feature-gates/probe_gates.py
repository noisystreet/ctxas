#!/usr/bin/env python3
"""用 `ptxas` 当 oracle，实测每条 PTX 指令要求的最低 `.target`（R5 规则表的证据来源）。

## 为什么能用 ptxas 测老架构

`ptxas -arch=sm_XX` 的 `XX` 只接受**它自己支持的编译目标**（CUDA 13.4 是 sm_75 起）。
但门槛判定走的是文件里的 `.target`，不是 `-arch`：

    .target sm_75 + cp.async，`-arch=sm_80` 汇编
    -> Feature 'cp.async' requires .target sm_80 or higher

所以只要固定 `-arch=sm_89`（能编译）而把 `.target` 逐个调低，就能测出「sm_20 起哪一档开始不行」。
`.version` 要跟着 `.target` 走 —— 太新的 `.version` 配老 `.target` 会被拒，
所以先用空 kernel 探出该 target 能用的最高 `.version`。

## 判据

对每条特征，从低到高扫 target，**第一次汇编成功**的那档就是它的门槛；
同时抓 ptxas 的 `requires .target sm_YY or higher` 文案做交叉验证。
两处对不上就是脚本或模板有问题，宁可报错也不写进规则表。
"""
from __future__ import annotations

import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

PTXAS = "/usr/local/cuda/bin/ptxas"
COMPILE_ARCH = "sm_89"  # 只决定「ptxas 能不能编译」，与门槛判定无关
TARGETS = [
    "sm_20", "sm_21", "sm_30", "sm_32", "sm_35", "sm_37", "sm_50", "sm_52", "sm_53",
    "sm_60", "sm_61", "sm_62", "sm_70", "sm_72", "sm_75", "sm_80", "sm_86", "sm_89", "sm_90",
]
# 探测「该 target 能用多新的 .version」时的候选（从高到低试）
VERSIONS = ["8.0", "7.8", "7.4", "7.1", "7.0", "6.3", "6.1", "6.0",
            "5.0", "4.2", "4.1", "4.0", "3.1", "3.0"]


@dataclass(frozen=True)
class Feature:
    name: str  # 写进报告与规则表的可读名
    decls: tuple[str, ...]  # kernel 体内的寄存器/参数声明
    stmt: str  # 被测的那条指令


# 全部取自 hacc 真实产物的形态（`spike/instruction-set/mnemonics.txt` 的全名示例）。
FEATURES = [
    Feature("shf.l.wrap", (".reg .b32 %r<4>;",), "shf.l.wrap.b32 %r1, %r2, %r3, 4;"),
    Feature("shf.r.wrap", (".reg .b32 %r<4>;",), "shf.r.wrap.b32 %r1, %r2, %r3, 4;"),
    Feature("atom.global.cas.b32", (".reg .b32 %r<4>;", ".reg .b64 %rd<2>;"),
            "atom.global.cas.b32 %r1, [%rd1], %r2, %r3;"),
    Feature("atom.global.inc.u32", (".reg .b32 %r<3>;", ".reg .b64 %rd<2>;"),
            "atom.global.inc.u32 %r1, [%rd1], %r2;"),
    Feature("atom.global.add.f64", (".reg .f64 %fd<3>;", ".reg .b64 %rd<2>;"),
            "atom.global.add.f64 %fd1, [%rd1], %fd2;"),
    Feature("atom.global.max.u64", (".reg .b64 %rd<4>;",),
            "atom.global.max.u64 %rd1, [%rd2], %rd3;"),
    Feature("atom.global.max.s64", (".reg .s64 %sd<4>;",),
            "atom.global.max.s64 %sd1, [%sd2], %sd3;"),
    Feature("atom.global.min.u64", (".reg .b64 %rd<4>;",),
            "atom.global.min.u64 %rd1, [%rd2], %rd3;"),
    Feature("atom.global.min.s64", (".reg .s64 %sd<4>;",),
            "atom.global.min.s64 %sd1, [%sd2], %sd3;"),
    Feature("atom.global.add.u64", (".reg .b64 %rd<4>;",),
            "atom.global.add.u64 %rd1, [%rd2], %rd3;"),
    Feature("cp.async.cg", (".reg .b32 %r<2>;", ".reg .b64 %rd<2>;"),
            "cp.async.cg.shared.global [%r1], [%rd1], 16;"),
    Feature("cp.async.wait_group", (), "cp.async.wait_group 1;"),
    Feature("vote.sync.all", (".reg .b32 %r<2>;", ".reg .pred %p<3>;"),
            "vote.sync.all.pred %p1, %p2, 0xffffffff;"),
    Feature("shfl.sync.down", (".reg .b32 %r<4>;", ".reg .pred %p<2>;"),
            "shfl.sync.down.b32 %r1|%p1, %r2, %r3, 31, 0xffffffff;"),
    Feature("cp.async.ca", (".reg .b32 %r<2>;", ".reg .b64 %rd<2>;"),
            "cp.async.ca.shared.global [%r1], [%rd1], 4;"),
    Feature("cp.async.commit_group", (), "cp.async.commit_group;"),
    Feature("bar.red.popc.u32", (".reg .b32 %r<2>;",), "bar.red.popc.u32 %r1, 0, 1;"),
    Feature("bar.sync", (), "bar.sync 0;"),
    Feature("activemask.b32", (".reg .b32 %r<2>;",), "activemask.b32 %r1;"),
    Feature("vote.sync.ballot", (".reg .b32 %r<2>;", ".reg .pred %p<2>;"),
            "vote.sync.ballot.b32 %r1, %p1, 0xffffffff;"),
    Feature("shfl.sync.idx", (".reg .b32 %r<4>;", ".reg .pred %p<2>;"),
            "shfl.sync.idx.b32 %r1|%p1, %r2, %r3, 31, 0xffffffff;"),
    Feature("ld.global.nc", (".reg .f32 %f<2>;", ".reg .b64 %rd<2>;"),
            "ld.global.nc.f32 %f1, [%rd1];"),
    Feature("wmma.load.a.f16", (".reg .b32 %r<9>;", ".reg .b64 %rd<2>;"),
            "wmma.load.a.sync.aligned.row.m16n16k16.f16 "
            "{%r1, %r2, %r3, %r4, %r5, %r6, %r7, %r8}, [%rd1];"),
    Feature("wmma.load.c.f32", (".reg .f32 %f<9>;", ".reg .b64 %rd<2>;"),
            "wmma.load.c.sync.aligned.row.m16n16k16.f32 "
            "{%f1, %f2, %f3, %f4, %f5, %f6, %f7, %f8}, [%rd1];"),
    Feature("prmt.b32", (".reg .b32 %r<5>;",), "prmt.b32 %r1, %r2, %r3, %r4;"),
    Feature("brev.b32", (".reg .b32 %r<3>;",), "brev.b32 %r1, %r2;"),
    Feature("popc.b32", (".reg .b32 %r<3>;",), "popc.b32 %r1, %r2;"),
    Feature("clz.b32", (".reg .b32 %r<3>;",), "clz.b32 %r1, %r2;"),
    Feature("cvt.rn.f16.f32", (".reg .b16 %h1;", ".reg .f32 %f<2>;"),
            "cvt.rn.f16.f32 %h1, %f1;"),
    Feature("fma.rn.f32", (".reg .f32 %f<5>;",), "fma.rn.f32 %f1, %f2, %f3, %f4;"),
    Feature("mul.wide.s32", (".reg .b32 %r<3>;", ".reg .b64 %rd<2>;"),
            "mul.wide.s32 %rd1, %r1, %r2;"),
    Feature("mad.lo.s32", (".reg .b32 %r<5>;",), "mad.lo.s32 %r1, %r2, %r3, %r4;"),
    Feature("sub.s64", (".reg .b64 %rd<4>;",), "sub.s64 %rd1, %rd2, %rd3;"),
    Feature("membar.gl", (), "membar.gl;"),
    Feature("trap", (), "trap;"),
]

REQUIRES = re.compile(r"requires \.target (sm_\d+)")


def assemble(version: str, target: str, body: list[str]) -> tuple[bool, str]:
    """返回 (是否成功, ptxas 输出)。"""
    lines = [f".version {version}", f".target {target}", ".address_size 64", ".visible .entry k()", "{"]
    lines += ["\t" + b for b in body]
    lines += ["\tret;", "}"]
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "k.ptx"
        src.write_text("\n".join(lines) + "\n", encoding="utf-8")
        proc = subprocess.run(
            [PTXAS, f"-arch={COMPILE_ARCH}", str(src), "-o", str(Path(tmp) / "k.cubin")],
            capture_output=True, text=True,
        )
        return proc.returncode == 0, (proc.stdout + proc.stderr).strip()


def usable_version(target: str) -> str | None:
    """该 target 能用的最高 .version（用空 kernel 探）。"""
    for version in VERSIONS:
        ok, _ = assemble(version, target, [])
        if ok:
            return version
    return None


def main() -> int:
    versions = {t: usable_version(t) for t in TARGETS}
    missing = [t for t in TARGETS if versions[t] is None]
    if missing:
        print(f"# 这些 target 连空 kernel 都编不过，已跳过：{', '.join(missing)}\n", file=sys.stderr)
    usable = [t for t in TARGETS if versions[t] is not None]

    print(f"# oracle: {PTXAS}（-arch={COMPILE_ARCH}，门槛按文件里的 .target 判）")
    print(f"# 每个 target 用的 .version：{'; '.join(f'{t}={versions[t]}' for t in usable)}\n")
    print(f"{'feature':<24} {'最低 target':<12} {'ptxas 文案':<20} 一致")
    print("-" * 78)

    bad = 0
    for feat in FEATURES:
        body = list(feat.decls) + [feat.stmt]
        lowest = None
        hint = ""
        for target in usable:
            ok, out = assemble(versions[target], target, body)
            if ok:
                lowest = target
                break
            match = REQUIRES.search(out)
            if match and not hint:
                hint = match.group(1)
        if lowest is None:
            print(f"{feat.name:<24} {'（全档失败）':<12} {hint:<20} ✗")
            print(f"    最后一条 ptxas 输出：{out.splitlines()[0] if out else ''}")
            bad += 1
            continue
        agrees = (hint == lowest) or (not hint)
        if not agrees:
            bad += 1
        print(f"{feat.name:<24} {lowest:<12} {hint or '-':<20} {'✓' if agrees else '✗ 不一致'}")

    print()
    if bad:
        print(f"# {bad} 条需要人看：要么模板本身不合法，要么文案与扫描结果不一致", file=sys.stderr)
        return 1
    print("# 全部一致")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
