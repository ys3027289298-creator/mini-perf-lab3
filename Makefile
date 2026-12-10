CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

ifeq ($(MODE),asan)
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_url_dec build/$(MODE)/bench_url_dec

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/p3_url_dec.o: src/p3_url_dec.c include/p3_url_dec.h | build/$(MODE)
	$(CC) $(CFLAGS) -O3 -march=native -funroll-loops -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o build/$(MODE)/p3_url_dec.o
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_url_dec: tests/test_url_dec.c build/$(MODE)/p3_url_dec.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/p3_url_dec.o $(LDFLAGS) -o $@

build/$(MODE)/bench_url_dec: tests/bench_url_dec.c build/$(MODE)/p3_url_dec.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/p3_url_dec.o build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/heap_url_dec: tests/heap_check_url_dec.c build/$(MODE)/p3_url_dec.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/p3_url_dec.o $(LDFLAGS) -ldl -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_url_dec

heap-url: build/plain/heap_url_dec
	./build/plain/heap_url_dec

bench: all
	python3 bench/bench.py

bench-url-dec: build/$(MODE)/bench_url_dec
	./build/$(MODE)/bench_url_dec

bench-accept: all
	python3 -I bench/bench_url_decode_accept.py

clean:
	rm -rf build

.PHONY: all test heap-url bench bench-url-dec bench-accept clean
