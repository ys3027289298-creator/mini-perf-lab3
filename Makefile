CC ?= gcc
PY ?= python3
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

# Python 扩展的头文件路径；拿不到就不构建扩展（ctypes 路径仍可用）
PY_INC := $(shell $(PY) -c "import sysconfig;print(sysconfig.get_paths()['include'])" 2>/dev/null)
EXT_SUFFIX := $(shell $(PY) -c "import sysconfig;print(sysconfig.get_config_var('EXT_SUFFIX') or '.so')" 2>/dev/null)
EXT_SO := $(if $(PY_INC),build/$(MODE)/_p3b64$(if $(EXT_SUFFIX),$(EXT_SUFFIX),.so))

OBJS := build/$(MODE)/perf3.o build/$(MODE)/p3_b64.o

all: build/$(MODE)/libperf3.so build/$(MODE)/libperf3_old.so \
     build/$(MODE)/test_perf3 build/$(MODE)/test_b64 \
     build/$(MODE)/bench_b64 $(EXT_SO)

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c include/perf3.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/p3_b64.o: src/p3_b64.c include/p3_b64.h include/perf3.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: $(OBJS)
	$(CC) -shared $^ $(LDFLAGS) -o $@

# 旧实现的逐字副本，只给验收基准做 A/B 对照用（不参与测试与产品路径）
build/$(MODE)/libperf3_old.so: tests/bench_b64_baseline.c | build/$(MODE)
	$(CC) $(CFLAGS) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< $(OBJS) $(LDFLAGS) -o $@

build/$(MODE)/test_b64: tests/test_b64.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -o $@

# 只测内核的纯 C 微基准（新实现 vs 旧实现逐字副本，A/B 同机同进程）
build/$(MODE)/bench_b64: tests/bench_b64.c tests/bench_b64_baseline.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $^ $(LDFLAGS) -o $@

# 高性能 Base64 的 CPython 扩展。ctypes 的单次调用开销就占满了 1 µs 预算，
# 因此高频路径直接走扩展；它和 libperf3.so 各自内联同一份 SIMD 内核。
$(EXT_SO): python/_p3b64.c | build/$(MODE)
	$(CC) $(BASE) -I$(PY_INC) -shared $< $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_b64
	$(PY) tests/test_b64_py.py

# Base64 专项验收：正确性 / 基线对照 / 性能档位 / 内存 / 填充与长度
bench-b64: all
	$(PY) bench/bench_b64.py

bench: all
	$(PY) bench/bench.py

clean:
	rm -rf build

.PHONY: all test bench bench-b64 clean
