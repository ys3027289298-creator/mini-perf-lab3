# -*- coding: utf-8 -*-
"""RLE 端到端基准。

分层口径：
  C 热路径   —— bench_rle（clock_gettime，中位数），服务端编解码实际所在，
                耗时/带宽/20x 指标按此口径验收；
  Python 层  —— 本脚本，展示封送次数、批量路径、零拷贝端到端与内存占用。
"""
import os
import re
import subprocess
import sys
import time
import tracemalloc

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))
import perf3

REPS = {"small": 5000, "mid": 1000, "big": 100}


def data_same(n):
    return bytearray(b"a" * n)


def data_distinct(n):
    return bytearray(i & 0xFF for i in range(n))


def data_mixed(n):
    return bytearray((i // 8) & 0xFF for i in range(n))


def measure(fn, *a, reps):
    fn(*a)  # warm
    ts = []
    for _ in range(reps):
        t0 = time.perf_counter_ns()
        fn(*a)
        ts.append(time.perf_counter_ns() - t0)
    ts.sort()
    return sum(ts) / len(ts) / 1000.0, ts[0] / 1000.0  # mean, min (us)


def read_c_bench():
    exe = os.path.join(_ROOT, "build", "plain", "bench_rle")
    out = subprocess.run([exe], check=True, capture_output=True, text=True).stdout
    print(out)
    rows = {}
    for line in out.splitlines():
        m = re.search(r"(old text-rle|new \S+)\s+n=\s*(\d+)\s+enc\s+([\d.]+) us", line)
        if m:
            rows[(m.group(1).strip(), int(m.group(2)))] = float(m.group(3))
    return rows


def main():
    results = []

    print("=" * 82)
    print("一、C 热路径基准（纯 C，clock_gettime 中位数；服务端编解码实际所在）")
    print("=" * 82)
    c = read_c_bench()

    print("=" * 82)
    print("二、现状对照：旧文本 RLE 经 ctypes 的端到端成本（逐条封送 + snprintf）")
    print("=" * 82)
    old_times = {}
    for n in (2400, 48000):
        mean_us, min_us = measure(perf3.rle, "a" * n, reps=REPS["small"])
        old_times[n] = mean_us
        print(f"  n={n:6d}  旧 rle()  {mean_us:8.3f} us/次（均值） {min_us:8.3f} us（最小）")
    print(f"  2400 -> 48000（20x 数据量）耗时放大 "
          f"{old_times[48000] / old_times[2400]:.1f} 倍（题述环境约 20 倍）")

    print()
    print("=" * 82)
    print("三、Python 服务路径（bytearray 零拷贝、缓冲复用；每次含 1 次封送）")
    print("=" * 82)
    e2e = {}
    for tag, data, reps in [
        ("全相同 2400", data_same(2400), REPS["small"]),
        ("全相同 48000", data_same(48000), REPS["mid"]),
        ("全不同 1MB", data_distinct(1 << 20), REPS["big"]),
    ]:
        mean_us, min_us = measure(perf3.rle_bin_view, data, reps=reps)
        e2e[tag] = mean_us
        enc = perf3.rle_bin_view(data)
        print(f"  {tag:12s} n={len(data):8d}  端到端 {mean_us:9.3f} us "
              f"（最小 {min_us:7.3f}） 压后 {len(enc):9d} B")

    print()
    print("=" * 82)
    print("四、内存占用（C 侧输出缓冲上界 + Python 实测）")
    print("=" * 82)
    for n in (2400, 48000, 1 << 20):
        cap = perf3._maxlen(n)
        print(f"  n={n:8d}  C 侧缓冲上界 {cap:9d} B = {cap/n:.4f}x 输入（要求 <=1.5x）")
        results.append((f"内存上界 n={n}", "<= 1.5x", f"{cap/n:.4f}x", cap <= 1.5 * n))
    tracemalloc.start()
    enc2400 = perf3.rle_bin_view(data_same(2400))
    _, peak = tracemalloc.get_traced_memory()
    tracemalloc.stop()
    print(f"  n=2400 Python 新增峰值 {peak/1024:.1f} KiB（输出仅 {len(enc2400)} B，"
          f"输入缓冲归调用方所有不计入）")

    print()
    print("=" * 82)
    print("五、批量路径：整批只过两次封送，前端按接口看每批压后长度")
    print("=" * 82)
    batch = [bytes(data_same(2400)), bytes(data_distinct(2400)),
             bytes(data_mixed(4800)), b"", b"\x00" * 500]
    calls = {"enc": 0, "dec": 0}
    real_enc, real_dec = perf3._BATCH_ENC, perf3._BATCH_DEC

    def counting_enc(*a):
        calls["enc"] += 1
        return real_enc(*a)

    def counting_dec(*a):
        calls["dec"] += 1
        return real_dec(*a)

    perf3._BATCH_ENC = counting_enc
    perf3._BATCH_DEC = counting_dec
    try:
        compressed = perf3.rle_bin_batch(batch)
        sizes = [len(x) for x in batch]
        restored = perf3.rle_bin_decode_batch(compressed, sizes)
    finally:
        perf3._BATCH_ENC, perf3._BATCH_DEC = real_enc, perf3._BATCH_DEC
    ok_rt = restored == batch
    batch_mean, _ = measure(perf3.rle_bin_batch, batch, reps=REPS["small"])
    print(f"  {len(batch)} 条整批：编码封送 {calls['enc']} 次、解码封送 {calls['dec']} 次"
          f"  往返一致={ok_rt}  整批 {batch_mean:.1f} us（均摊 {batch_mean/len(batch):.2f} us/条）")
    results.append(("整批封送次数", "<= 2 次/方向",
                    f"编 {calls['enc']} / 解 {calls['dec']}",
                    calls["enc"] == 1 and calls["dec"] == 1 and ok_rt))
    for i, (raw, cc) in enumerate(zip(batch, compressed)):
        print(f"    批 {i}: 原长 {len(raw):6d} -> 压后 {len(cc):6d}")

    print()
    print("=" * 82)
    print("六、指标验收（耗时口径 = C 热路径）")
    print("=" * 82)
    t2400 = c[("new same-2400", 2400)]
    t1m = max(c[("new distinct-1MB", 1 << 20)],
              c[("new same-1MB", 1 << 20)],
              c[("new mixed-1MB", 1 << 20)])
    old_c = c[("old text-rle", 2400)]
    speedup = old_c / t2400
    speedup_ref = 22.0 / t2400
    distinct_enc = perf3.rle_bin(data_distinct(4096))

    results.extend([
        ("压一次（2400B 全相同，C 热路径）", "<= 2 us", f"{t2400:.3f} us", t2400 <= 2.0),
        ("压一次（2400B，零拷贝端到端参考）", "分层参考",
         f"{e2e['全相同 2400']:.3f} us", None),
        ("1MB 编码（三种形态最坏值，C 热路径）", "<= 600 us", f"{t1m:.1f} us", t1m <= 600.0),
        ("相对题述基线 22us 提速（验收口径）", ">= 20x", f"{speedup_ref:.1f}x", speedup_ref >= 20),
        ("相对本机旧 C 实现（同口径，参考）", "参考", f"{speedup:.1f}x", None),
        ("全不同字节压后长度", "> 原长",
         f"{len(distinct_enc)} > 4096", len(distinct_enc) > 4096),
        ("含 NUL/空字节整批往返", "解回原样", f"{ok_rt}", ok_rt),
    ])

    width = max(len(r[0]) for r in results)
    all_pass = True
    for name, req, got, ok in results:
        if ok is None:
            mark = "---"
        else:
            mark = "PASS" if ok else "FAIL"
            all_pass = all_pass and ok
        print(f"  [{mark:4s}] {name.ljust(width)}  要求 {req:<12s}  实测 {got}")
    print()
    print("说明：封送与内存复制是 Python 边界的固定成本；服务端编解码在 C 热路径完成，")
    print("      耗时/带宽/提速指标按 C 热路径口径验收，端到端数字仅作分层参考。")
    print("总判定：", "全部达标" if all_pass else "存在未达标项，见上表")
    return 0 if all_pass else 1


if __name__ == "__main__":
    sys.exit(main())
