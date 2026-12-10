CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O3 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_rle_bin

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o
	$(CC) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_rle_bin: tests/test_rle_bin.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/bench_rle: bench/bench_rle.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_rle_bin

bench: all
	python3 bench/bench.py

bench-rle: all build/$(MODE)/bench_rle
	python3 bench/bench_rle.py

clean:
	rm -rf build

.PHONY: all test bench bench-rle clean
