CC ?= gcc
PY ?= python3
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

# Python 扩展头文件与后缀；拿不到头文件时不构建扩展（ctypes 路径仍可用）
PY_INC := $(shell $(PY) -c "import sysconfig;print(sysconfig.get_paths()['include'])" 2>/dev/null)
EXT_SUFFIX := $(shell $(PY) -c "import sysconfig;print(sysconfig.get_config_var('EXT_SUFFIX') or '.so')" 2>/dev/null)
EXT_SO := $(if $(PY_INC),build/$(MODE)/_p3escape$(if $(EXT_SUFFIX),$(EXT_SUFFIX),.so))

OBJS := build/$(MODE)/perf3.o build/$(MODE)/escape_html.o

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_escape \
     build/$(MODE)/test_escape_alloc build/$(MODE)/bench_escape_c $(EXT_SO)

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c include/perf3.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/escape_html.o: src/escape_html.c include/perf3.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: $(OBJS)
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_escape: tests/test_escape.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -o $@

# 链接期拦截 malloc/free：验证转义内核窗口内零堆分配（额外开销口径）
build/$(MODE)/test_escape_alloc: tests/test_escape_alloc.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -o $@

build/$(MODE)/bench_escape_c: tests/bench_escape_c.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -o $@

# 高性能 CPython 扩展：2400 字符 < 1us 预算下 ctypes 固定开销不够，
# 扩展直接走 CPython C API + 同一份 SSE2 内核。
$(EXT_SO): python/_p3escape.c $(OBJS) | build/$(MODE)
	$(CC) $(BASE) -I$(PY_INC) python/_p3escape.c $(OBJS) -shared $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_escape
	./build/$(MODE)/test_escape_alloc
	$(PY) -I tests/test_escape_py.py

bench-escape: all
	$(PY) -I bench/bench_escape_accept.py

bench-escape-c: all
	./build/$(MODE)/bench_escape_c

bench: all
	$(PY) -I bench/bench.py
	$(PY) -I bench/bench_escape_accept.py

clean:
	rm -rf build

.PHONY: all test bench bench-escape bench-escape-c clean
