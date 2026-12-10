CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_rev_alloc

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o
	$(CC) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

# 反转堆分配验证：拦截 malloc/calloc/realloc，断言 p3_strrev 窗口内零分配
build/$(MODE)/test_rev_alloc: tests/test_rev_alloc.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(BASE) -D_GNU_SOURCE $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_rev_alloc
	python3 tests/test_rev_py.py

# 反转专项验收：性能档位 + 奇偶长度 + 逐字符正确性
bench-rev: all
	python3 bench/bench_rev_accept.py

bench: all
	python3 bench/bench.py

clean:
	rm -rf build

.PHONY: all test bench clean
