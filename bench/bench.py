# -*- coding: utf-8 -*-
"""基线。"""
import os
import sys
import time
import random

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def timed(fn, *a):
    t0 = time.perf_counter()
    fn(*a)
    return time.perf_counter() - t0


def _strict_decode(data: bytes) -> bytes:
    """bench 内独立严格参考（与 C 实现无关）。"""
    table = {}
    for c in range(256):
        ch = chr(c)
        if "0" <= ch <= "9":
            table[c] = c - 48
        elif "A" <= ch <= "F":
            table[c] = c - 65 + 10
        elif "a" <= ch <= "f":
            table[c] = c - 97 + 10
        else:
            table[c] = -1
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        if data[i] == 0x25:
            if i + 2 >= n or table[data[i + 1]] < 0 or table[data[i + 2]] < 0:
                raise ValueError("invalid percent escape")
            out.append((table[data[i + 1]] << 4) | table[data[i + 2]])
            i += 3
        else:
            out.append(data[i])
            i += 1
    return bytes(out)


def _url_corpus(n: int, escfrac: float, seed: int) -> bytes:
    rng = random.Random(seed)
    words = [b"%E4%BD%A0", b"%E5%A5%BD", b"%20", b"%2F", b"%41", b"%C3%A9"]
    out = bytearray()
    while len(out) < n:
        if rng.random() < escfrac:
            w = rng.choice(words)
            if len(out) + len(w) > n:
                out.append(ord("a"))
                continue
            out += w
        else:
            out.append(ord("a") + rng.randrange(26))
            if len(out) < n and rng.randrange(2):
                out.append(ord(" "))
    return bytes(out[:n])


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
    print("逐条调用：上面每次调用都过一次封送")

    # ---- 严格百分号解码（perf-lab3 性能任务） ----
    print()
    small = _url_corpus(4800, 0.35, 7)
    assert perf3.url_decode(small) == _strict_decode(small), "small decode mismatch"
    for bad in (b"%", b"%2", b"%GG", b"%2G", b"%%41", b"% 20"):
        try:
            perf3.url_decode(bad)
            raise AssertionError("bad input accepted: %r" % bad)
        except perf3.UrlDecodeError:
            pass
    iters = 20000
    t_new = sum(timed(perf3.url_decode, small) for _ in range(iters)) / iters
    t_old = sum(timed(perf3.url_decode_legacy, small) for _ in range(iters)) / iters
    print(f"URL 解码 4800 字符（输出 {len(perf3.url_decode(small))} 字节，严格校验）")
    print(f"  新严格路径(精确分配) {t_new*1e6:8.2f} us/次")
    print(f"  仓库基线 p3_url_decode {t_old*1e6:8.2f} us/次  同口径 {t_old/t_new:5.1f}x")

    big = _url_corpus(6_400_000, 0.35, 11)
    assert perf3.url_decode(big) == _strict_decode(big), "6.4M decode mismatch"
    rounds = 7
    tb = min(timed(perf3.url_decode, big) for _ in range(rounds))
    to = min(timed(perf3.url_decode_legacy, big) for _ in range(rounds))
    print(f"URL 解码 6.4M 字符（输出 {len(perf3.url_decode(big))} 字节，best of {rounds}）")
    print(f"  新严格端到端 {tb*1e3:8.3f} ms   仓库基线 {to*1e3:8.3f} ms   加速 {to/tb:5.1f}x")
    print("完整验收：python3 -I bench/bench_url_decode_accept.py（写 artifacts/acceptance_url_decode.json）")


if __name__ == "__main__":
    main()
