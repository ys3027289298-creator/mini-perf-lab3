CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/p3_fast_url.o: src/p3_fast_url.c include/p3_fast_url.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o build/$(MODE)/p3_fast_url.o
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o build/$(MODE)/p3_fast_url.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o build/$(MODE)/p3_fast_url.o $(LDFLAGS) -o $@

build/$(MODE)/test_fast_url: tests/test_fast_url.c build/$(MODE)/perf3.o build/$(MODE)/p3_fast_url.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o build/$(MODE)/p3_fast_url.o $(LDFLAGS) -o $@

build/$(MODE)/bench_fast_url: tests/bench_fast_url.c build/$(MODE)/perf3.o build/$(MODE)/p3_fast_url.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/perf3.o build/$(MODE)/p3_fast_url.o $(LDFLAGS) -o $@

test: all build/$(MODE)/test_fast_url
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_fast_url

bench: all
	python3 bench/bench.py

bench-url: build/$(MODE)/bench_fast_url
	./build/$(MODE)/bench_fast_url

clean:
	rm -rf build

.PHONY: all test bench bench-url clean
