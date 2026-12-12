CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/test_is_alpha build/$(MODE)/bench_is_alpha

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o
	$(CC) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_is_alpha: tests/test_is_alpha.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/bench_is_alpha: bench/bench_is_alpha.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_is_alpha
	python3 tests/test_is_alpha_py.py

bench: all
	python3 bench/bench.py
	python3 bench/bench_is_alpha.py

clean:
	rm -rf build

.PHONY: all test bench clean
