CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
ifeq ($(MODE),asan)
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer
else
SAN :=
endif
CFLAGS := $(BASE) $(SAN)
LDFLAGS := $(SAN)

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/test_numcheck build/$(MODE)/bench_numcheck

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/numcheck.o: src/numcheck.c | build/$(MODE)
	$(CC) $(CFLAGS) -O3 -c $< -o $@

build/$(MODE)/numcheck_avx2.o: src/numcheck_avx2.c | build/$(MODE)
	$(CC) $(CFLAGS) -O3 -mavx2 -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o build/$(MODE)/numcheck.o build/$(MODE)/numcheck_avx2.o
	$(CC) -shared $^ $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_numcheck: tests/test_numcheck.c build/$(MODE)/numcheck.o build/$(MODE)/numcheck_avx2.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/numcheck.o build/$(MODE)/numcheck_avx2.o build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/bench_numcheck: tests/bench_numcheck.c build/$(MODE)/numcheck.o build/$(MODE)/numcheck_avx2.o build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -O3 $< build/$(MODE)/numcheck.o build/$(MODE)/numcheck_avx2.o build/$(MODE)/perf3.o $(LDFLAGS) -o $@

DATA_REPORT := data/report_numbers.txt

$(DATA_REPORT): scripts/gen_report.py python/numdata.py
	python3 scripts/gen_report.py

test: all $(DATA_REPORT)
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_numcheck
	python3 tests/test_numcheck.py

num-check: all
	./build/$(MODE)/test_numcheck

num-bench: all
	python3 bench/bench_numcheck.py

num-pipeline: all $(DATA_REPORT)
	python3 python/num_pipeline.py

bench: all $(DATA_REPORT)
	python3 bench/bench.py
	python3 bench/bench_numcheck.py

clean:
	rm -rf build

.PHONY: all test bench clean num-check num-bench num-pipeline
