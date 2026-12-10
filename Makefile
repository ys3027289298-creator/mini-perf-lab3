CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=

BUILD := build/$(MODE)
LIB := $(BUILD)/libperf3.so
SMOKE := $(BUILD)/test_perf3
SUF_TEST := $(BUILD)/test_suffix_batch
OBJS := $(BUILD)/perf3.o $(BUILD)/suffix_batch.o

all: $(LIB) $(SMOKE) $(SUF_TEST)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/perf3.o: src/perf3.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/suffix_batch.o: src/suffix_batch.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(LIB): $(OBJS)
	$(CC) -shared $^ $(LDFLAGS) -o $@

$(SMOKE): tests/test_perf3.c $(BUILD)/perf3.o | $(BUILD)
	$(CC) $(CFLAGS) -include stdlib.h $< $(BUILD)/perf3.o $(LDFLAGS) -o $@

$(SUF_TEST): tests/test_suffix_batch.c $(OBJS) | $(BUILD)
	$(CC) $(CFLAGS) $< $(OBJS) $(LDFLAGS) -o $@

# C 侧：原有冒烟用例 + 后缀专项（正确性 + 50ns/40us/缩放硬门禁，退出码即判据）
test: all
	./$(SMOKE)
	./$(SUF_TEST)

test-py: all
	python3 tests/test_suffix_batch.py
	python3 tests/test_server.py

bench: all
	python3 bench/bench.py

# 后缀专项验收基准（封送计数钩子 / 100x / 全量一致性 / 缩放，写 last_run.json + 路由库）
bench-suffix: all
	python3 bench/bench_suffix.py

# 命令行取数：路由表最近批次与阈值点
report:
	python3 bench/report.py

server: all
	python3 server/app.py

# 一键验收：C 硬门禁 + Python 契约/接口测试 + 阈值基准
check: test test-py bench-suffix
	@echo ""
	@echo "================ make check 全部通过 ================"

clean:
	rm -rf build

.PHONY: all test test-py bench bench-suffix report server check clean
