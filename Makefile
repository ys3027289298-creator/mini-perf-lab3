CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
# 热匹配模块单独开 O3：段扫描/memchr 候选循环更紧凑（门限证据按此构建口径）
GF_CFLAGS := $(BASE) -O3
LDFLAGS :=

LIB_OBJS := build/$(MODE)/perf3.o build/$(MODE)/globfast.o

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 build/$(MODE)/test_globfast

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c include/perf3.h include/globfast.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/globfast.o: src/globfast.c include/globfast.h | build/$(MODE)
	$(CC) $(GF_CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: $(LIB_OBJS)
	$(CC) -shared $(LIB_OBJS) $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o build/$(MODE)/globfast.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o build/$(MODE)/globfast.o $(LDFLAGS) -o $@

build/$(MODE)/test_globfast: tests/test_globfast.c build/$(MODE)/globfast.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/globfast.o build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_globfast --json artifacts/glob_acceptance.json

test-glob: all
	./build/$(MODE)/test_globfast --json artifacts/glob_acceptance.json

acceptance: all
	./build/$(MODE)/test_globfast --json artifacts/glob_acceptance.json
	python3 -I bench/glob_acceptance.py

bench: all
	python3 bench/bench.py

bench-glob: all
	python3 -I bench/glob_bench.py

clean:
	rm -rf build

.PHONY: all test test-glob acceptance bench bench-glob clean
