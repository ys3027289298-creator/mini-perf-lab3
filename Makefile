CC ?= gcc
PY ?= python3
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
# tokx 热循环是一趟线性扫描 + SIMD，单独提到 -O3（向量内核另带 target 属性）。
TOKX_OPT ?= -O3
MODE ?= plain
ifeq ($(MODE),asan)
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer
else
SAN :=
endif
CFLAGS := $(BASE) $(SAN)
LDFLAGS := $(SAN)

OBJS := build/$(MODE)/perf3.o build/$(MODE)/tokx.o

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/test_tokx build/$(MODE)/heap_tokx build/$(MODE)/bench_tokx

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c include/perf3.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/tokx.o: src/tokx.c include/tokx.h | build/$(MODE)
	$(CC) $(CFLAGS) $(TOKX_OPT) -c $< -o $@

build/$(MODE)/libperf3.so: $(OBJS)
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_tokx: tests/test_tokx.c build/$(MODE)/tokx.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/tokx.o $(LDFLAGS) -o $@

# malloc 插桩与 ASan 分配器冲突，heap_tokx 只在 plain 模式构建/运行。
build/$(MODE)/heap_tokx: tests/heap_tokx.c build/$(MODE)/tokx.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/tokx.o build/$(MODE)/perf3.o -ldl \
		-Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=realloc $(LDFLAGS) -o $@

build/$(MODE)/bench_tokx: tests/bench_tokx.c build/$(MODE)/tokx.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $(TOKX_OPT) $< build/$(MODE)/tokx.o build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_tokx
ifeq ($(MODE),plain)
	./build/$(MODE)/heap_tokx
	$(PY) -I tests/test_tokx_py.py
	$(PY) -I tests/marshal_check.py
	$(PY) -I tests/test_split_server.py
endif

test-tokx: all
	./build/$(MODE)/test_tokx
	./build/$(MODE)/heap_tokx
	$(PY) -I tests/test_tokx_py.py
	$(PY) -I tests/marshal_check.py

bench: all
	$(PY) bench/bench.py
	./build/$(MODE)/bench_tokx
	$(PY) -I bench/bench_tokx.py

bench-tokx: all
	./build/$(MODE)/bench_tokx --gate
	$(PY) -I bench/bench_tokx.py

accept: all
	bash acceptance/run_acceptance.sh

clean:
	rm -rf build

-include $(wildcard build/*/*.d)

.PHONY: all test bench bench-tokx test-tokx accept clean
