#!/usr/bin/env python3
"""kernel 参数偏移的实测规则（ptxas 当 oracle，2026-12-20）。

为什么要测：`lower` 与 `cubin/nv_info` 以前**各写了一份**偏移算法，规则还不一样
（一个只在写了 `.align` 才对、一个按 size 对齐）。`(.u32, .u64)` 这种次序上
两边给出 0x164 / 0x168 两个答案 —— 只有 ptxas 能判谁对。

做法：对若干参数签名 ptxas 汇编 → nvdisasm 看 `ld.param` 落到哪个 `c[0x0][0x1xx]`。
（参数起点 0x160 见 `spike/word3/`、`spike/sass-mem/`。）
每个参数都 `st.global` 存一下 —— 否则 ptxas 会把没人用的 `ld.param` 折掉（第一版就没匹配到）。

用法：python3 probe.py        （需要 PATH 里有 ptxas + nvdisasm）
输出快照：param-layout.txt
"""
from __future__ import annotations

import pathlib
import re
import subprocess
import tempfile

CASES = [
    ("u32,u64,u32",
     [".param .u32 a", ".param .u64 b", ".param .u32 c"]),
    ("u32,align16_b8_12,u32",
     [".param .u32 a", ".param .align 16 .b8 s[12]", ".param .u32 b"]),
    ("u32,b8_8,u32", [".param .u32 a", ".param .b8 s[8]", ".param .u32 b"]),
    ("u32,b8_12,u32", [".param .u32 a", ".param .b8 s[12]", ".param .u32 b"]),
    ("u32,b8_3,u32", [".param .u32 a", ".param .b8 s[3]", ".param .u32 b"]),
    ("u64,u32,u32", [".param .u64 a", ".param .u32 b", ".param .u32 c"]),
]

HEAD = """.version 7.0
.target sm_80
.address_size 64

.global .align 8 .b8 out[64];

.visible .entry k({params})
{{
\t.reg .b64 %rd<4>;
\t.reg .b32 %r<8>;
{body}
\tret;
}}
"""


def build_case(params: list[str]) -> str:
    body = []
    for i, decl in enumerate(params):
        name = decl.split()[-1].split("[")[0]  # `.b8 s[12]` → s
        if decl.rstrip().endswith("]"):
            # `.b8 s[N]`：按 u32 读第一个字（只要看偏移）；数组名要写 `[s+0]` 才被接受
            body.append(f"\tld.param.u32 %r{i + 1}, [{name}+0];")
            body.append(f"\tst.global.u32 [out+{4 * i}], %r{i + 1};")
        elif ".u64" in decl:
            body.append(f"\tld.param.u64 %rd{i + 1}, [{name}];")
            body.append(f"\tst.global.u64 [out+{8 * i}], %rd{i + 1};")
        else:
            body.append(f"\tld.param.u32 %r{i + 1}, [{name}];")
            body.append(f"\tst.global.u32 [out+{4 * i}], %r{i + 1};")
    return HEAD.format(params=", ".join(params), body="\n".join(body))


def main() -> int:
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        for name, params in CASES:
            src = work / f"{name}.ptx"
            src.write_text(build_case(params), encoding="utf-8")
            cubin = work / f"{name}.cubin"
            r = subprocess.run(["ptxas", "-arch=sm_80", str(src), "-o", str(cubin)],
                               capture_output=True, text=True)
            if r.returncode != 0:
                print(f"## {name}: ptxas 拒绝 —— {r.stderr.strip().splitlines()[0]}")
                continue
            out = subprocess.run(["nvdisasm", "-c", str(cubin)], capture_output=True,
                                 text=True).stdout
            offs = [m.group(1) for m in re.finditer(r"c\[0x0\]\[(0x1[0-9a-f]{2})\]", out)]
            offs = [o for o in offs if o != "0x118"]  # 全局内存描述符，不是参数
            print(f"## {name}")
            print(f"   c[0x0][...] = {', '.join(sorted(offs))}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
