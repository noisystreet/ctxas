# spike/lib —— 探针脚本的公共工具

`cubin_tool.py` 收拢了 `spike/` 下被复制过 8 次的样板：读 `.text`、调 nvdisasm、
改字节再判定。

## 用法

```python
import sys, pathlib
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "lib"))
from cubin_tool import load_text, split_insns, disasm, probe_field
```

主要函数：

| 函数 | 用途 |
| --- | --- |
| `find_text_section(cubin)` | 返回 `.text.*` 的 (文件偏移, 长度) |
| `load_text(cubin)` / `split_insns(text)` | 取字节并切成 16 字节一条 |
| `disasm(path)` | 反汇编成不带地址/分号的文本行，与 `split_insns` 一一对应 |
| `patch_bytes(blob, off, {rel: val})` | 改字节，返回新 bytes |
| `probe_field(cubin, idx, {rel: [...]}, workdir)` | 在一条指令上试多个取值，一次问完 |

命令行自测：

```bash
python3 cubin_tool.py <file.cubin>    # 打印每条指令的文本 + 四个 word
```

## 老 spike 里的副本没动

`spike/sass-golden/`、`spike/sass-pred/` 等目录里的 `read_text` / `disasm` 副本
**保持原样**。那些脚本是「当时怎么做的」的记录 —— 改成就地 import 会让
「当时的做法」消失，而这份记录本身有价值。

**新写的 spike 请直接用库**，别再复制。
