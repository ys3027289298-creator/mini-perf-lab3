CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

ifeq ($(MODE),asan)
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_center build/$(MODE)/bench_center

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/p3_center.o: src/p3_center.c include/p3_center.h | build/$(MODE)
	$(CC) $(CFLAGS) -O3 -march=native -funroll-loops -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o build/$(MODE)/p3_center.o
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_center: tests/test_center.c build/$(MODE)/p3_center.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/p3_center.o $(LDFLAGS) -o $@

build/$(MODE)/bench_center: tests/bench_center.c build/$(MODE)/p3_center.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/p3_center.o build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_center

bench: all
	python3 bench/bench.py

bench-center: build/$(MODE)/bench_center
	./build/$(MODE)/bench_center

bench-center-accept: all
	python3 -I bench/bench_center_accept.py

clean:
	rm -rf build

.PHONY: all test bench bench-center bench-center-accept clean
