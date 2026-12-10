CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/test_hash build/$(MODE)/test_hash_alloc build/$(MODE)/bench_hash_c

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o
	$(CC) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

# 哈希专项：逐字节 oracle / 向量 / guard-page 单遍 / 批量对账
build/$(MODE)/test_hash: tests/test_hash.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

# 哈希专项：链接期拦截 malloc，断言哈希窗口内零分配
build/$(MODE)/test_hash_alloc: tests/test_hash_alloc.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -D_GNU_SOURCE $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

# 哈希专项：纯 C 1..100 MiB 档位微基准（带锚点判定）
build/$(MODE)/bench_hash_c: tests/bench_hash_c.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_hash
	./build/$(MODE)/test_hash_alloc
	python3 -I tests/test_hash_py.py

bench: all
	python3 bench/bench.py

# 长串单遍哈希完整验收：纯 C 档位 + Python 八条约束判定（退出码即结论）
bench-hash: all
	./build/$(MODE)/bench_hash_c
	python3 bench/bench_hash_accept.py

clean:
	rm -rf build

.PHONY: all test bench bench-hash clean
