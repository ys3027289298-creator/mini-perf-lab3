CC ?= gcc
PY ?= python3
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

OBJS := build/$(MODE)/perf3.o build/$(MODE)/p3_upper.o
LEGACY_OBJ := build/$(MODE)/upper_legacy.o

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/test_upper build/$(MODE)/test_upper_alloc \
     build/$(MODE)/bench_upper_c

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c include/perf3.h include/p3_upper.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/p3_upper.o: src/p3_upper.c include/p3_upper.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/upper_legacy.o: tests/upper_legacy.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: $(OBJS)
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< $(OBJS) $(LDFLAGS) -o $@

# 大写任务 C 权威验收（正确性差分 + 性能硬门限 + JSON 证据）
build/$(MODE)/test_upper: tests/test_upper.c $(OBJS) $(LEGACY_OBJ) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(LEGACY_OBJ) $(OBJS) $(LDFLAGS) -o $@

# 大写任务 malloc 插桩零分配验收
build/$(MODE)/test_upper_alloc: tests/test_upper_alloc.c $(OBJS) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -o $@

# 大写内核 A/B 微基准（新内核 vs 任务前逐字旧循环）
build/$(MODE)/bench_upper_c: tests/bench_upper_c.c $(OBJS) $(LEGACY_OBJ) | build/$(MODE)
	$(CC) $(CFLAGS) $< $(LEGACY_OBJ) $(OBJS) $(LDFLAGS) -o $@

# 原有冒烟 + 大写全套 C/Python 验收
test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_upper --json artifacts/upper_acceptance.json
	./build/$(MODE)/test_upper_alloc
	$(PY) -I tests/test_upper_py.py

# 只跑大写 C 验收（含 JSON 落盘）
test-upper-c: all
	./build/$(MODE)/test_upper --json artifacts/upper_acceptance.json

test-upper-alloc: all
	./build/$(MODE)/test_upper_alloc

test-upper-py: all
	$(PY) -I tests/test_upper_py.py

bench-upper-c: all
	./build/$(MODE)/bench_upper_c

# Python/ctypes 全档验收 + 批量 A/B + SQLite 基准表 + JSON 证据
# （先跑 C 权威门限生成 artifacts/upper_acceptance.json，Python 证据会对账）
bench-upper: all test-upper-c
	$(PY) -I bench/bench_upper_accept.py

# 仅刷新 SQLite 基准表
db-upper: all
	$(PY) -I bench/upper_db.py

# 服务端 + 前端看板（默认 127.0.0.1:8771，可用 UPPER_PORT 覆盖）
serve-upper: all
	$(PY) -I server/upper_server.py --port $${UPPER_PORT:-8771}

test-upper-server: all
	$(PY) -I tests/test_upper_server.py

# 大写任务完整验收：C 硬门限 + 零分配 + Python 正确性/封送 +
# Python 性能矩阵/DB 证据 + 服务端端到端
accept-upper: test bench-upper test-upper-server

bench: all
	$(PY) bench/bench.py

# ASan+UBSan 复查大写模块（延迟硬门限在插桩构建下自动跳过）
asan-upper:
	mkdir -p build/asan
	$(CC) $(BASE) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude \
		-c src/p3_upper.c -o build/asan/p3_upper.o
	$(CC) $(BASE) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude \
		-c tests/upper_legacy.c -o build/asan/upper_legacy.o
	$(CC) $(BASE) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude \
		tests/test_upper.c build/asan/upper_legacy.o build/asan/p3_upper.o \
		-o build/asan/test_upper
	ASAN_OPTIONS=detect_leaks=0 ./build/asan/test_upper
	$(CC) $(BASE) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude \
		tests/test_upper_alloc.c build/asan/p3_upper.o -o build/asan/test_upper_alloc
	ASAN_OPTIONS=detect_leaks=0 ./build/asan/test_upper_alloc

clean:
	rm -rf build

.PHONY: all test bench clean test-upper-c test-upper-alloc test-upper-py \
        bench-upper-c bench-upper db-upper serve-upper test-upper-server \
        accept-upper asan-upper
