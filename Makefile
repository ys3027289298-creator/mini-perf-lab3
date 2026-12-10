CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
# 限段切分热模块单独提到 -O3：热循环是一趟线性扫描 + 掩码记账，O3 调度更紧。
FAST_OPT ?= -O3
MODE ?= plain
ifeq ($(MODE),asan)
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer
else
SAN :=
endif
CFLAGS := $(BASE) $(SAN)
LDFLAGS := $(SAN)

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_split_limit

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/split_limit.o: src/split_limit.c include/split_limit.h | build/$(MODE)
	$(CC) $(CFLAGS) $(FAST_OPT) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o build/$(MODE)/split_limit.o
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_split_limit: tests/test_split_limit.c build/$(MODE)/split_limit.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/split_limit.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_split_limit
	python3 -I tests/test_split_limit.py

test-py: all
	python3 -m unittest discover -s tests -p 'test_*.py' -v

bench: all
	python3 -I bench/bench.py
	python3 -I bench/bench_split_limit.py

bench-split: all
	python3 -I bench/bench_split_limit.py

accept: all
	python3 -I bench/bench_split_limit.py

serve: all
	python3 server/app.py

clean:
	rm -rf build

.PHONY: all test test-py bench bench-split accept serve clean
