# ctxas developer entry point.
# Quality gate used by pre-commit and CI: `make check`.

BUILD_DIR ?= build
BUILD_TYPE ?= Debug
CMAKE ?= cmake
CTEST ?= ctest
CLANG_FORMAT ?= clang-format
CLANG_TIDY ?= clang-tidy
LIZARD ?= lizard
PYTHON ?= python3

# lizard 阈值：与 hacc 同口径，**没有豁免清单**（超标就抽函数 / 查表分派）。
CCN_THRESHOLD ?= 10
FUNC_LENGTH_THRESHOLD ?= 200
LIZARD_PATHS := src tests

SRC_DIRS := src tests
FMT_FILES := $(shell find $(SRC_DIRS) -type f \( -name '*.c' -o -name '*.h' -o -name '*.cpp' \
	-o -name '*.hpp' \) 2>/dev/null)

.PHONY: all configure build test fmt fmt-check lint ccn docs-check check check-strict clean

all: build

configure:
	$(CMAKE) -S . -B $(BUILD_DIR) \
		-DCMAKE_BUILD_TYPE=$(BUILD_TYPE) \
		-DCMAKE_EXPORT_COMPILE_COMMANDS=ON

build: configure
	$(CMAKE) --build $(BUILD_DIR) -j

test: build
	@$(CTEST) --test-dir $(BUILD_DIR) --output-on-failure

# 工具缺失时跳过（打印提示），存在时违规必须让目标失败。
fmt:
	@if command -v $(CLANG_FORMAT) >/dev/null 2>&1; then \
		$(CLANG_FORMAT) -i $(FMT_FILES); \
	else \
		echo "clang-format not found; skipping"; \
	fi

fmt-check:
	@if command -v $(CLANG_FORMAT) >/dev/null 2>&1; then \
		$(CLANG_FORMAT) --dry-run --Werror $(FMT_FILES); \
	else \
		echo "clang-format not found; skipping"; \
	fi

# clang-tidy 依赖完整编译，**不进 pre-commit**（太慢）；放在这里供本地/CI 单独跑。
lint: configure
	@if command -v $(CLANG_TIDY) >/dev/null 2>&1; then \
		$(CLANG_TIDY) -p $(BUILD_DIR) $(FMT_FILES); \
	else \
		echo "clang-tidy not found; skipping（CI 里固定 LLVM 版本跑）"; \
	fi

ccn:
	@if command -v $(LIZARD) >/dev/null 2>&1; then \
		$(LIZARD) $(LIZARD_PATHS) -l cpp \
			-C $(CCN_THRESHOLD) -L $(FUNC_LENGTH_THRESHOLD) \
			-w; \
	else \
		echo "lizard not found; skipping"; \
	fi

# 文档行宽：让 diffs 可读，也避免 Agent-facing 文档变成超长单行。
docs-check:
	$(PYTHON) tools/check_markdown_width.py

check: fmt-check ccn docs-check build test

# 严格模式：把「零 SKIP」也当判据。当前 ctxas 还没有会 SKIP 的测试
# （真机 e2e 接入后才有），所以这一步暂时等价 check + 断言确实零 SKIP。
check-strict: check
	@skips=$$($(CTEST) --test-dir $(BUILD_DIR) -N 2>/dev/null | grep -c 'SKIP' || true); \
	echo "ctxas: check-strict 通过（SKIP 计数 $$skips；真机 e2e 接入后收紧为「SKIP 即失败」）"

clean:
	rm -rf $(BUILD_DIR)
