CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

# perf4：词反转专项，开 O3 + 本机指令集（BMI2/AVX2，源码内有 SSE2/标量兜底）
P4_CFLAGS ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -O3 -march=native -fPIC

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/libperf4.so build/$(MODE)/test_perf4 build/$(MODE)/bench_rev

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o
	$(CC) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3

bench: all
	python3 bench/bench.py

# ---------- perf4：词反转 + 空白归一化 ----------
build/$(MODE)/perf4.o: src/perf4.c | build/$(MODE)
	$(CC) $(P4_CFLAGS) -c $< -o $@

build/$(MODE)/libperf4.so: build/$(MODE)/perf4.o
	$(CC) -shared $< -o $@

build/$(MODE)/test_perf4: tests/test_perf4.c build/$(MODE)/perf4.o | build/$(MODE)
	$(CC) $(P4_CFLAGS) -include stdlib.h $< build/$(MODE)/perf4.o -o $@

build/$(MODE)/bench_rev: bench/bench_rev.c build/$(MODE)/perf4.o | build/$(MODE)
	$(CC) $(P4_CFLAGS) -include stdlib.h $< build/$(MODE)/perf4.o -o $@

build/$(MODE)/mem_probe: bench/mem_probe.c | build/$(MODE)
	$(CC) $(P4_CFLAGS) $< -o $@

perf4: build/$(MODE)/libperf4.so build/$(MODE)/test_perf4 build/$(MODE)/bench_rev \
       build/$(MODE)/mem_probe

mem4: perf4
	./build/$(MODE)/mem_probe

test4: perf4
	./build/$(MODE)/test_perf4

# 一体化验证：C 微基准 + Python 对拍/基线/内存探针 + artifacts/perf4_report.json
bench4: perf4
	python3 bench/bench_rev.py

bench4-c: perf4
	./build/$(MODE)/bench_rev

clean:
	rm -rf build

.PHONY: all test bench clean perf4 test4 bench4
