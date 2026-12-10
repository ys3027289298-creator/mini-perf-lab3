# -*- coding: utf-8 -*-
"""
p3_hash_fnv 长串单遍化的 Python 侧验收（python3 -I tests/test_hash_py.py）。

覆盖任务约束中适合在 Python 侧机械核对的部分：
  R4 结果与逐字节算的完全一致（独立 Python oracle，含随机/全字节/Unicode/大串）
  R5 空串 == 偏移基值 2166136261
  R1 一兆整批只过一次 FFI：动态包装计数 + AST 统计生产函数里的 FFI 调用点
  R6 C 核心只走一遍串：对 src/perf3.c 做源码结构断言（函数体内无 strlen、
     只有一个以 n 为界的循环）
  业务语义：桶号 = hash % nbuckets，同串同桶、范围合法、分布不塌缩
C 侧的 guard-page / 零分配 / 性能档位见 tests/test_hash.c、
tests/test_hash_alloc.c、bench/bench_hash_accept.py。
"""
import ast
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
CHECKS = 0


def check(cond, msg):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError(msg)


def fnv1a32_oracle(data):
    """逐字节 FNV-1a 32 位参考实现（与 C 核心同一定义，独立书写）。"""
    h = 2166136261
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def test_vectors_and_empty():
    # R5：空串必须是偏移基值（FNV offset basis）
    check(perf3.hash_fnv_len(b"") == 2166136261, "bytes 空串不是偏移基值")
    check(perf3.hash_fnv_len("") == 2166136261, "str 空串不是偏移基值")
    check(perf3.hash_fnv("") == 2166136261, "旧 hash_fnv 空串不是偏移基值")
    check(perf3.FNV1A_OFFSET_BASIS_32 == 0x811C9DC5 == 2166136261, "常量错误")

    # FNV-1a 32 已知向量
    vectors = {
        b"a": 0xE40C292C,
        b"b": 0xE70C2DE5,
        b"c": 0xE60C2C52,
        b"abc": 0x1A47E90B,
        b"hello world": 0xD58B3FA7,
    }
    for data, want in vectors.items():
        check(perf3.hash_fnv_len(data) == want,
              f"向量不符 {data!r}: {perf3.hash_fnv_len(data):08x} != {want:08x}")
        check(perf3.hash_fnv_batch([data])[0] == want, f"批量向量不符 {data!r}")
    print("R5 空串=偏移基值 + 标准向量: PASS")


def test_oracle_random_and_unicode():
    rng = random.Random(20261211)
    # 边界长度 + 随机全字节
    sizes = [0, 1, 2, 3, 7, 8, 15, 16, 31, 32, 63, 64, 255, 256, 257,
             1024, 4096, 65537]
    for n in sizes:
        data = bytes(rng.randrange(256) for _ in range(n))
        want = fnv1a32_oracle(data)
        check(perf3.hash_fnv_len(data) == want, f"bytes oracle 不符 n={n}")
    # 旧 str 入口按 UTF-8 编码；ASCII 文本的编码字节就是自身，单独对账
    for n in (0, 1, 3, 64, 256, 4096):
        s = "".join(chr(32 + rng.randrange(95)) for _ in range(n))
        check(perf3.hash_fnv(s) == fnv1a32_oracle(s.encode("ascii")),
              f"ASCII str 入口不符 n={n}")
    # 含 NUL / 0xff 的特殊字节
    for data in (b"\x00", b"\x00\x00\x00", b"\xff" * 100,
                bytes(range(256)) * 4, b"a\x00b\x00c\xff"):
        check(perf3.hash_fnv_len(data) == fnv1a32_oracle(data), "特殊字节不符")
    # Unicode 文本：旧入口与 hash_fnv_len(str) 都走 UTF-8 语义（优先零拷贝
    # 指针路径），与逐字节 oracle 对账
    for s in ("", "a", "abc", "中文索引路径", "héllo wörld", "😀🚀桶号"):
        want = fnv1a32_oracle(s.encode("utf-8"))
        check(perf3.hash_fnv(s) == want, f"Unicode 旧入口对账失败: {s!r}")
        check(perf3.hash_fnv_len(s) == want, f"Unicode hash_fnv_len(str) 对账失败: {s!r}")
    # 1 MiB ASCII str 走零拷贝指针路径，与 oracle 一致
    big_s = ("FNV-1a single-pass check 0123456789 " * (1024 * 1024 // 40 + 1))[:1024 * 1024]
    check(perf3.hash_fnv_len(big_s) == fnv1a32_oracle(big_s.encode("ascii")),
          "1 MiB str 零拷贝路径与 oracle 不一致")
    # 1 MiB 整串与逐字节 oracle 完全一致（约 0.1s 级 Python 参考）
    big = (b"FNV-1a single-pass check 0123456789 " * (1024 * 1024 // 40 + 1))[:1024 * 1024]
    check(perf3.hash_fnv_len(big) == fnv1a32_oracle(big), "1 MiB 与 oracle 不一致")
    print("R4 逐字节一致性（边界/随机/全字节/Unicode/1MiB）: PASS")


def test_batch_marshal_once():
    # R1：总载荷恰好 1 MiB 的整批（1024 条 × 1024 字节，8 个不同缓冲循环引用）
    pool = [bytes((k * 31 + j * 7) & 0xFF for j in range(1024)) for k in range(8)]
    batch = [pool[i % 8] for i in range(1024)]
    total = sum(len(b) for b in batch)
    check(total == 1024 * 1024, f"批载荷应为 1 MiB，实际 {total}")

    calls = {"batch": 0, "len": 0}
    real_batch = perf3._p3_hash_fnv_batch
    real_len = perf3._p3_hash_fnv_len

    def counted_batch(ptrs, lens, outs, n):
        calls["batch"] += 1
        return real_batch(ptrs, lens, outs, n)

    def counted_len(data, n):
        calls["len"] += 1
        return real_len(data, n)

    perf3._p3_hash_fnv_batch = counted_batch
    try:
        res = perf3.hash_fnv_batch(batch)
    finally:
        perf3._p3_hash_fnv_batch = real_batch
    check(calls["batch"] == 1, f"整批应只发起 1 次 FFI，实测 {calls['batch']}")
    check(len(res) == len(batch), "批量结果条数不符")
    for i, b in enumerate(batch):
        check(res[i] == perf3.hash_fnv_len(b), f"批量第 {i} 条与单核心不一致")

    # 对照：逐条入口对同样 1024 条要发起 1024 次 FFI
    perf3._p3_hash_fnv_len = counted_len
    try:
        per = [perf3.hash_fnv_len(b) for b in batch[:64]]
    finally:
        perf3._p3_hash_fnv_len = real_len
    check(calls["len"] == 64, f"逐条路径 FFI 计数应为 64，实测 {calls['len']}")
    check(all(per[i] == res[i] for i in range(64)), "逐条/批量结果不一致")

    # 空批不发起调用、返回空列表
    check(perf3.hash_fnv_batch([]) == [], "空批应返回 []")
    print("R1 1MiB 整批仅 1 次 FFI（对照逐条 64 次）+ 结果对账: PASS")


class _FfiCallCounter(ast.NodeVisitor):
    """统计一个函数源码里对指定模块句柄的直接调用次数。"""
    def __init__(self, handle_name):
        self.handle_name = handle_name
        self.calls = 0

    def visit_Call(self, node):
        f = node.func
        if isinstance(f, ast.Name) and f.id == self.handle_name:
            self.calls += 1
        self.generic_visit(node)


def test_binding_ast_single_ffi():
    # 生产代码 hash_fnv_batch 的函数体里只能有一个 FFI 调用点
    tree = ast.parse(__import__("inspect").getsource(perf3.hash_fnv_batch))
    cc = _FfiCallCounter("_p3_hash_fnv_batch")
    cc.visit(tree)
    check(cc.calls == 1, f"hash_fnv_batch 内 FFI 调用点={cc.calls}（要求 1）")

    tree2 = ast.parse(__import__("inspect").getsource(perf3.hash_fnv_len))
    cc2 = _FfiCallCounter("_p3_hash_fnv_len")
    cc2.visit(tree2)
    check(cc2.calls == 1, f"hash_fnv_len 内 FFI 调用点={cc2.calls}（要求 1）")
    print("R1/R6 绑定层 AST：每个入口恰好一个 FFI 调用点: PASS")


def test_c_core_single_pass_source():
    # R6 源码结构断言：抽取 p3_hash_fnv_len 的函数体（花括号配对），
    # 其中不得出现 strlen/p3_strlen，且只有一个以 n 为界的字节循环。
    src_path = os.path.join(ROOT, "src", "perf3.c")
    with open(src_path, encoding="utf-8") as f:
        src = f.read()
    marker = "unsigned p3_hash_fnv_len(const void *data, size_t n) {"
    start = src.index(marker)
    brace = src.index("{", start)
    depth = 0
    end = None
    for i in range(brace, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                end = i + 1
                break
    check(end is not None, "找不到 p3_hash_fnv_len 函数体")
    body = src[brace:end]
    check("strlen" not in body, "核心函数体内出现 strlen（仍在量长度）")
    check("malloc" not in body and "calloc" not in body and "realloc" not in body,
          "核心函数体内出现堆分配")
    loop_count = body.count("for (") + body.count("while (")
    check(loop_count == 1, f"核心应只有一个循环，实际 {loop_count}")
    check("i < n" in body, "循环必须以显式长度 n 为界")
    # 旧 ABI 包装器必须委托给单遍核心，而不是自带第二套哈希循环
    legacy_marker = "unsigned p3_hash_fnv(const char *s) {"
    ls = src.index(legacy_marker)
    lb = src.index("{", ls)
    ld = 0
    le = None
    for i in range(lb, len(src)):
        if src[i] == "{":
            ld += 1
        elif src[i] == "}":
            ld -= 1
            if ld == 0:
                le = i + 1
                break
    legacy_body = src[lb:le]
    check("p3_hash_fnv_len(s, p3_strlen(s))" in legacy_body,
          "旧 p3_hash_fnv 应委托单遍核心")
    print("R6 C 核心源码：无 strlen、无分配、单循环以 n 为界: PASS")


def test_bucket_semantics():
    # 业务用法：哈希落索引表，前端按接口看桶号
    for s in ("user:1001", "user:1002", "order:20261211:88", "中文键", ""):
        h = perf3.hash_fnv(s)
        b = perf3.bucket_fnv(s, 1024)
        check(b == h % 1024 and 0 <= b < 1024, f"桶号错误 {s!r}")
        check(perf3.bucket_fnv(s, 1024) == b, "同串桶号不稳定")
    check(perf3.bucket_fnv("", 1024) == 2166136261 % 1024, "空串桶号应为基值取模")
    # 10000 个键在 1024 桶上不应塌缩到少数桶（FNV 扩散性）
    rng = random.Random(7)
    buckets = [0] * 1024
    for i in range(10000):
        key = f"index-key-{rng.randrange(10**9)}-{i}".encode()
        buckets[perf3.hash_fnv_len(key) % 1024] += 1
    mx = max(buckets)
    used = sum(1 for c in buckets if c)
    check(used > 1000, f"桶覆盖过少: {used}")
    check(mx < 80, f"单桶过热: max={mx}")
    print(f"桶号语义 + 分布（10000 键 / 1024 桶，占用 {used}，最长桶 {mx}）: PASS")


if __name__ == "__main__":
    test_vectors_and_empty()
    test_oracle_random_and_unicode()
    test_batch_marshal_once()
    test_binding_ast_single_ffi()
    test_c_core_single_pass_source()
    test_bucket_semantics()
    print(f"\nPython 哈希验收全部通过（{CHECKS} 项断言）")
