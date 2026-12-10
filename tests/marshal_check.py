# -*- coding: utf-8 -*-
"""题面第 1 条“整串只过两次封送”的核对脚本。

动态口径：
  * 每次 split_fast 只产生 1 次到 libperf3.so 的 FFI 调用（C 账本
    sf_stats 与 Python 包装账本同时计数）；
  * 整串字节数作为一次入参跨越边界（c_input_bytes == 串长）；
  * 结果是一张边界表/一个块，由一次调用带回（c_result_bytes > 0）；
    段内容按需用 ctypes 直接读已返回的内存，不再发起切分 FFI；
  * 2,000 段与 200,000 段两档都是 1 次调用，不随段数增长。

静态口径：
  * 用 AST 扫描 python/splitfast.py，确认没有任何 ``LIB.sf_*`` 调用
    出现在 for/while 循环体内（即不存在逐段封送路径）；
  * split_fast / split_packed / split_owned 三个公开入口各自只发起
    一次 C 调用。

可直接 ``python3 -I tests/marshal_check.py``；失败以非零退出。
"""
import ast
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "python"))

import splitfast  # noqa: E402

FAILURES = []


def check(cond, msg):
    print(("  ok   " if cond else "  FAIL ") + msg)
    if not cond:
        FAILURES.append(msg)


def fixture(n):
    return (",".join("seg%017d" % i for i in range(n))).encode("ascii")


def static_scan():
    path = os.path.join(ROOT, "python", "splitfast.py")
    tree = ast.parse(open(path, encoding="utf-8").read(), filename=path)

    # 1) 任何 LIB.sf_* / LIB.<other> 调用都不得位于循环体内
    loop_calls = []

    class Visitor(ast.NodeVisitor):
        def visit_For(self, node):
            self._scan_loop(node)
            self.generic_visit(node)

        def visit_While(self, node):
            self._scan_loop(node)
            self.generic_visit(node)

        def _scan_loop(self, loop):
            for sub in ast.walk(loop):
                if isinstance(sub, ast.Call) and isinstance(sub.func, ast.Attribute):
                    val = sub.func.value
                    if isinstance(val, ast.Name) and val.id == "LIB":
                        loop_calls.append((sub.func.attr, getattr(sub, "lineno", 0)))

    Visitor().visit(tree)
    check(not loop_calls, "静态：splitfast.py 循环体内无 LIB.* FFI 调用（发现 %r）" % loop_calls[:5])

    # 2) 三个公开入口函数体内各恰好调用一次 LIB.sf_*
    wanted = {
        "split_fast": "sf_index_alloc",
        "split_packed": "sf_cut_blob",
        "split_owned": "sf_split_owned",
    }
    for fn_name, c_call in wanted.items():
        fn = next((n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == fn_name), None)
        check(fn is not None, "静态：存在公开入口 %s" % fn_name)
        if fn is None:
            continue
        calls = [n.func.attr for n in ast.walk(fn)
                 if isinstance(n, ast.Call) and isinstance(n.func, ast.Attribute)
                 and isinstance(n.func.value, ast.Name) and n.func.value.id == "LIB"]
        check(calls == [c_call], "静态：%s 只发起一次 %s（实际 %s）" % (fn_name, c_call, calls))


def dynamic_ledger():
    splitfast.ledger_reset()
    for n in (1, 2000, 200000):
        data = fixture(n) if n > 1 else b"a,b"
        L = len(data)
        before = splitfast.ledger()
        with splitfast.split_fast(data, ",") as res:
            count = res.count
            # 读几段（含首末）不允许产生新的切分 FFI
            _ = res.segment_bytes(0)
            _ = res.segment_bytes(count - 1)
        after = splitfast.ledger()
        py_calls = after["py_ffi_calls"] - before["py_ffi_calls"]
        c_calls = after["c_calls"] - before["c_calls"]
        c_in = after["c_input_bytes"] - before["c_input_bytes"]
        check(count == n if n > 1 else count == 2,
              "动态 N=%d：段数=%d" % (n, count))
        check(py_calls == 1, "动态 N=%d：Python 包装 FFI 次数=%d（应为 1）" % (n, py_calls))
        check(c_calls == 1, "动态 N=%d：C 账本调用次数=%d（应为 1）" % (n, c_calls))
        check(c_in == L, "动态 N=%d：整串入站字节=%d（串长 %d）" % (n, c_in, L))
        check(after["c_result_bytes"] > before["c_result_bytes"],
              "动态 N=%d：结果表/块随一次调用带回" % n)

    led = splitfast.ledger()
    check(led["py_ffi_calls"] == 3 and led["c_calls"] == 3,
          "总账本：三档各 1 次，累计 py=%s c=%s" % (led["py_ffi_calls"], led["c_calls"]))

    # 对照：旧 p3_split 逐段 malloc 的绑定路径本身不是本验收路径，
    # 这里只确认新路径没有逐段封送——用 2000 段结果的访问次数佐证：
    data = fixture(2000)
    splitfast.ledger_reset()
    with splitfast.split_fast(data, ",") as res:
        full = res.to_list()  # 纯 ctypes 内存读取 + Python bytes 切片
    led = splitfast.ledger()
    check(len(full) == 2000 and led["py_ffi_calls"] == 1,
          "物化 2000 段后切分 FFI 仍只有 1 次（实际 %d）" % led["py_ffi_calls"])


def main() -> int:
    print("== 两次封送核对（splitfast） ==")
    static_scan()
    dynamic_ledger()
    if FAILURES:
        print("MARSHAL CHECK FAIL: %d 项 -> %s" % (len(FAILURES), FAILURES))
        return 1
    print("MARSHAL CHECK PASS：整串每次切分只过两次边界（入站 1 次整串 + "
          "出站 1 次整块结果），无逐段封送。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
