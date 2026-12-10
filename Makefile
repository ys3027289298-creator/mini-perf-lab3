CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
# 切分热循环单独用 -O3：一趟线性扫描 + 顺序写，调度/向量化更紧。
FAST_OPT ?= -O3
MODE ?= plain
ifeq ($(MODE),asan)
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer
else
SAN :=
endif
CFLAGS := $(BASE) $(SAN)
LDFLAGS := $(SAN)
WRAP := -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=realloc

ALL_BINS := build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
            build/$(MODE)/test_splitfast build/$(MODE)/heap_split

all: $(ALL_BINS)

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/splitfast.o: src/splitfast.c include/splitfast.h | build/$(MODE)
	$(CC) $(CFLAGS) $(FAST_OPT) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o build/$(MODE)/splitfast.o
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_splitfast: tests/test_splitfast.c build/$(MODE)/splitfast.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/splitfast.o $(LDFLAGS) -o $@

# 堆占用验收：--wrap 把本可执行文件里的 malloc/free/realloc 全部重定向到
# tests/heap_split.c 的请求字节记账包装器（只插桩本程序）。
build/$(MODE)/heap_split: tests/heap_split.c build/$(MODE)/splitfast.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/splitfast.o build/$(MODE)/perf3.o $(LDFLAGS) $(WRAP) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_splitfast
	python3 -I tests/test_split_py.py

test-c: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_splitfast

test-py: all
	python3 -I -m unittest discover -s tests -p 'test_*.py' -v

heap: build/$(MODE)/heap_split
	./build/$(MODE)/heap_split build/$(MODE)/heap_split.json

bench: all
	python3 bench/bench.py
	python3 -I bench/bench_split_fast.py

bench-split: all
	python3 -I bench/bench_split_fast.py

# Python 侧性能闸门 + 逐档扫描 + 报告/基准表落库
gate: all
	python3 -I acceptance/accept.py

# 题面八条判据的一键全量验收（构建 -> C 测试 -> 堆插桩 -> Python 对拍 ->
# 封送核对 -> 服务端集成 -> 性能闸门/逐档 -> 真实服务冒烟 -> 报告）。
accept:
	bash acceptance/run_acceptance.sh

serve: all
	SPLIT_HOST=127.0.0.1 SPLIT_PORT=18103 python3 -I server/split_server.py

clean:
	rm -rf build

.PHONY: all test test-c test-py heap bench bench-split gate accept serve clean
