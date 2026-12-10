CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

# CPython 扩展：有开发头文件就编译，没有就静默跳过（perf3.py 会退回 ctypes 路径）
PYTHON ?= python3
PY_INC := $(shell $(PYTHON)-config --includes 2>/dev/null)
PY_EXT := $(shell $(PYTHON)-config --extension-suffix 2>/dev/null)
HAVE_PY := $(shell $(PYTHON)-config --includes >/dev/null 2>&1 && echo 1)

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/test_trim_alloc
ifeq ($(HAVE_PY),1)
all: build/$(MODE)/perf3_native$(PY_EXT)
endif

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o
	$(CC) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

# 去空白堆分配验证：拦截 malloc/calloc/realloc，断言窗口内零分配
build/$(MODE)/test_trim_alloc: tests/test_trim_alloc.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(BASE) -D_GNU_SOURCE $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

# CPython 原生绑定：只在有 python3-config 时构建
build/$(MODE)/perf3_native$(PY_EXT): python/perf3_native.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(BASE) $(PY_INC) -shared $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_trim_alloc
	PYTHONPATH=build/$(MODE):python python3 -I tests/test_trim_py.py

bench: all
	python3 -I bench/bench.py
	PYTHONPATH=build/$(MODE):python python3 -I bench/bench_trim.py

clean:
	rm -rf build

.PHONY: all test bench clean
