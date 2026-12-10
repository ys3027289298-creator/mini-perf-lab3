# -*- coding: utf-8 -*-
"""基线。"""
import os
import sys
import time
import random
import urllib.parse

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def timed(fn, *a):
    t0 = time.perf_counter()
    fn(*a)
    return time.perf_counter() - t0


def main():
    n = 2000
    line = ",".join("k%d" % i for i in range(n))
    print("parts =", n)
    print(f"  strlen     {timed(perf3.strlen, line)*1e3:8.2f} ms")
    print(f"  split      {timed(perf3.split, line, ',')*1e3:8.2f} ms")
    print(f"  rev        {timed(perf3.rev, line)*1e3:8.2f} ms")
    print(f"  rle        {timed(perf3.rle, line)*1e3:8.2f} ms")
    print(f"  hash       {timed(perf3.hash_fnv, line)*1e3:8.2f} ms")
    print()

    # ---- URL 百分号编码：4800 字节，约 15% 字符需转义（上报串真实分布） ----
    random.seed(1)
    safe = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~"
    need = b" !*'();:@&=+$,/?#[]" + bytes(range(1, 32)) + bytes(range(128, 256))
    data = bytes(random.choice(safe if random.random() > 0.15 else need)
                 for _ in range(4800))
    assert perf3.url_encode(data) == urllib.parse.quote(data, safe="").encode()
    iters = 20000
    t_fast = sum(timed(perf3.url_encode, data) for _ in range(iters)) / iters
    t_py = sum(timed(urllib.parse.quote, data, "") for _ in range(iters)) / iters
    print(f"URL 编码 4800 字节（转义 ~15%，输出 {len(perf3.url_encode(data))} 字节）")
    print(f"  本库 C      {t_fast*1e6:8.2f} us")
    print(f"  urllib.quote{t_py*1e6:8.2f} us   加速 {t_py/t_fast:6.1f}x")
    print()
    print("逐条调用：上面每次调用都过一次封送")


if __name__ == "__main__":
    main()
