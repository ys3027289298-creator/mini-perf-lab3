CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

OBJS := build/$(MODE)/perf3.o build/$(MODE)/subst.o

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_subst

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/subst.o: src/subst.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: $(OBJS)
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_subst: tests/test_subst.c build/$(MODE)/subst.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/subst.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_subst
	P3_SUBST_FORCE=scalar ./build/$(MODE)/test_subst
	P3_SUBST_FORCE=avx2 ./build/$(MODE)/test_subst

bench: all
	python3 bench/bench.py
	python3 bench/bench_subst.py

bench-subst: all
	python3 bench/bench_subst.py

clean:
	rm -rf build

.PHONY: all test bench bench-subst clean
