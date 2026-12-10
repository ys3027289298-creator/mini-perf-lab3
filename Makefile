CC ?= gcc
BASE ?= -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O2 -fPIC
MODE ?= plain
CFLAGS := $(BASE)
LDFLAGS :=
PY ?= python3

all: build/$(MODE)/libperf3.so build/$(MODE)/test_perf3 \
     build/$(MODE)/test_ws build/$(MODE)/bench_ws_c

build/$(MODE):
	mkdir -p build/$(MODE)

build/$(MODE)/perf3.o: src/perf3.c include/perf3.h | build/$(MODE)
	$(CC) $(CFLAGS) -c $< -o $@

build/$(MODE)/libperf3.so: build/$(MODE)/perf3.o
	$(CC) -shared $< $(LDFLAGS) -o $@

build/$(MODE)/test_perf3: tests/test_perf3.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) -include stdlib.h $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/test_ws: tests/test_ws.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

build/$(MODE)/bench_ws_c: tests/bench_ws_c.c build/$(MODE)/perf3.o | build/$(MODE)
	$(CC) $(CFLAGS) $< build/$(MODE)/perf3.o $(LDFLAGS) -o $@

test: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_ws
	$(PY) -I tests/test_ws_py.py
	$(PY) -I tests/test_ws_server.py

test-c: all
	./build/$(MODE)/test_perf3
	./build/$(MODE)/test_ws

test-py: all
	$(PY) -I tests/test_ws_py.py

test-server: all
	$(PY) -I tests/test_ws_server.py

bench: all
	$(PY) -I bench/bench.py
	$(PY) -I bench/ws_acceptance.py

bench-ws-c: all
	./build/$(MODE)/bench_ws_c 300

bench-ws: all
	$(PY) -I bench/ws_acceptance.py

run-server: all
	$(PY) -I server/api.py --port 18093

clean:
	rm -rf build

.PHONY: all test test-c test-py test-server bench bench-ws-c bench-ws run-server clean
