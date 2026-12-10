# -*- coding: utf-8 -*-
"""numcheck 任务的可执行验收（纯标准库 + ctypes，不依赖 numpy）。

直接运行：python3 tests/test_numcheck.py   （或 make test，会先编译 C 库）

对应题面硬性要求：
  1. 带正负号判真（+123 / -456 / +3.14 / -.5 …）；
  2. 恰好一个小数点判真（3.14 / 1. / .5 …）；
  3. 空串、带字母判假（"" / abc / 1e3 / 1a …）；
  4. 判一次 <= 20 ns、一百万条 <= 20 ms（由 bench_numcheck 子进程的
     C 基准与 Python ctypes 1M 计时双重门禁，结果落 artifacts/numcheck_bench.json）；
  5. 比现在快五十倍（Python 旧逐字符判定 vs C 快核最佳 ns，ratio>=50）；
  6. 上报文件 -> C 批量判定 -> 服务端/入库两路 + 报表统计，全链路对账。
另含：与仓库旧 p3_is_number 及独立 Python 预言机的大批量差分、
CRLF/空行/无结尾换行/JSON 上报、SQLite 与 TSV 落盘核验。
"""
import json
import os
import sqlite3
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "python"))
sys.path.insert(0, os.path.join(ROOT, "bench"))

_LIB_CANDIDATES = (
    os.path.join(ROOT, "build", "plain", "libperf3.so"),
    os.path.join(ROOT, "build", "asan", "libperf3.so"),
)
if not any(os.path.exists(p) for p in _LIB_CANDIDATES):
    subprocess.run(["make", "-C", ROOT, "build/plain/libperf3.so"], check=True)

import numcheck  # noqa: E402
import numdata  # noqa: E402
import num_pipeline  # noqa: E402

REPORT = os.path.join(ROOT, "data", "report_numbers.txt")
MANIFEST = os.path.splitext(REPORT)[0] + ".manifest.json"
PIPELINE_REPORT = os.path.join(ROOT, "artifacts", "pipeline", "report.json")
SERVER_TSV = os.path.join(ROOT, "artifacts", "pipeline", "server_path.tsv")
DB_PATH = os.path.join(ROOT, "data", "num_ingest.db")
BENCH_JSON = os.path.join(ROOT, "artifacts", "numcheck_bench.json")

FAILS = []


def check(name, cond, detail=""):
    print(("  PASS " if cond else "  FAIL ") + name +
          (("  -- " + str(detail)) if detail and not cond else ""))
    if not cond:
        FAILS.append(name)


# ---------- [A] 题面点名用例 ----------
NAMED_TRUE = ["+123", "-456", "+0", "-0", "3.14", "0.0", "1.", ".5",
              "+3.14", "-3.14", "+.5", "-.5", "+1.", "-1.", "123", "0",
              "+9" * 1 + ("9" * 58), "-" + "7" * 59, "1" * 60]
NAMED_FALSE = ["", "+", "-", ".", "1.2.3", "1..2", "abc", "1a", "a1",
               "1e3", "0x1F", "NaN", "Infinity", " 12", "12 ", "1\t2",
               "--1", "+-1", "1-2", "#1", "1_000", "  ", "\t", "9" * 60 + "a"]


def test_named():
    print("[A] 题面点名正确性（ctypes 公共入口，本机走 AVX2 分发）")
    for s in NAMED_TRUE:
        got = numcheck.is_number(s)
        check("真用例 %r -> True" % (s[:24] + ("…" if len(s) > 24 else "")),
              got is True, "got=%r" % got)
        check("  bytes/显式长度一致",
              numcheck.is_number_n(s.encode(), len(s.encode())) is True)
        check("  与旧 p3_is_number 同判", numcheck.p3_is_number(s) is True)
    for s in NAMED_FALSE:
        got = numcheck.is_number(s)
        check("假用例 %r -> False" % s, got is False, "got=%r" % got)
        check("  与旧 p3_is_number 同判", numcheck.p3_is_number(s) is False)


# ---------- [B] 独立预言机差分（str 级随机 + 语料全量） ----------
def test_oracle_fuzz():
    print("[B] 与 Python 独立预言机 / 旧 C 判定差分（50k 随机串）")
    rng = numdata.LCG(20261211)
    alphabet = "0123456789.+-abcABC \t,#_xX"
    mism_py = mism_old = 0
    for t in range(50000):
        n = rng.u32() % 80
        mode = t % 3
        chars = []
        for _ in range(n):
            if mode == 0:
                chars.append(alphabet[rng.u32() % len(alphabet)])
            elif mode == 1:
                chars.append(numdata._SHORT_VALID[rng.u32() % len(numdata._SHORT_VALID)])
            else:
                chars.append("0123456789."[rng.u32() % 11])
        s = "".join(chars)
        want = numdata.oracle_is_number(s)
        got = numcheck.is_number(s)
        old = numcheck.p3_is_number(s)
        if bool(got) != want:
            mism_py += 1
        if bool(old) != want:
            mism_old += 1
    check("50k 随机串 nc_is_number == Python 预言机", mism_py == 0, "mismatch=%d" % mism_py)
    check("50k 随机串 p3_is_number == Python 预言机", mism_old == 0, "mismatch=%d" % mism_old)

    # 随仓库交付的 10000 条语料全量逐条核对
    records = numdata.generate_records(10000)
    bad = [r for r in records if numcheck.is_number(r) != numdata.oracle_is_number(r)]
    check("交付语料 10000 条逐条与预言机一致", not bad, "bad=%d" % len(bad))


# ---------- [C] 批量 API + manifest 对账 ----------
def ensure_report():
    if not os.path.exists(REPORT):
        numdata.write_report(REPORT, numdata.DEFAULT_N, numdata.DEFAULT_SEED)
    if not os.path.exists(MANIFEST):
        records, manifest, _p = numdata.write_report(REPORT, numdata.DEFAULT_N,
                                                     numdata.DEFAULT_SEED)
        return manifest
    with open(MANIFEST, encoding="utf-8") as f:
        return json.load(f)


def test_batch_report(manifest):
    print("[C] 上报文件一次 ctypes 批量判定 + manifest/预言机对账")
    with open(REPORT, "rb") as f:
        buf = f.read()
    verdicts, labels, st, n = numcheck.classify_lines_ex(buf)
    lines = num_pipeline.split_lines(buf)
    check("分行数 == manifest n == 10000",
          n == manifest["expected"]["total"] == len(lines) == 10000,
          "n=%d lines=%d" % (n, len(lines)))

    oracle_bad = 0
    for i, ln in enumerate(lines):
        s = ln.decode("utf-8", errors="replace")
        if bool(verdicts[i]) != numdata.oracle_is_number(s):
            oracle_bad += 1
    check("10000 条批量结论与 Python 预言机逐条一致", oracle_bad == 0,
          "bad=%d" % oracle_bad)

    exp = manifest["expected"]
    check("stats.valid == manifest 期望 valid=%d" % exp["valid"],
          int(st.valid) == exp["valid"], "got=%d" % st.valid)
    check("stats.invalid == manifest 期望 invalid=%d" % exp["invalid"],
          int(st.invalid) == exp["invalid"], "got=%d" % st.invalid)
    check("stats.empty == manifest 期望 empty=%d" % exp["empty"],
          int(st.empty) == exp["empty"], "got=%d" % st.empty)
    check("records = valid + invalid", int(st.records) == int(st.valid) + int(st.invalid))
    shape_sum = sum(int(st.shape[i]) for i in range(1, 5))
    reason_sum = sum(int(st.reason[i]) for i in range(7))
    check("形态桶之和 == valid", shape_sum == int(st.valid), "shape_sum=%d" % shape_sum)
    check("原因桶之和 == invalid", reason_sum == int(st.invalid), "reason_sum=%d" % reason_sum)
    check("标签与结论一致（合法标签 1..4 / 非法 10..16）",
          all((1 <= int(labels[i]) <= 4) == bool(verdicts[i]) for i in range(n)))
    check("含字母原因计数 >= 1100（letter 分类配额）", int(st.reason[1]) >= 1100,
          "letter=%d" % st.reason[1])
    check("60 字符行被识别：max_len >= 60", int(st.max_len) >= 60, "max=%d" % st.max_len)

    # 无标签快批入口同样正确（AVX 单遍内核）
    vf, sf, nf = numcheck.classify_lines(buf)
    check("快批 nc_classify_lines 记录数一致", nf == n and int(sf.records) == n)
    diff = sum(1 for i in range(n) if bool(vf[i]) != bool(verdicts[i]))
    check("快批与富批 10000 条结论完全一致", diff == 0, "diff=%d" % diff)


# ---------- [D] 管道端到端 + 两路落盘 + CLI + 自定义格式 ----------
def test_pipeline_e2e():
    print("[D] 管道端到端：CLI 子进程 -> 服务端 TSV + SQLite + report.json")
    for p in (PIPELINE_REPORT, SERVER_TSV, DB_PATH):
        if os.path.exists(p):
            os.remove(p)
    proc = subprocess.run(
        [sys.executable, os.path.join(ROOT, "python", "num_pipeline.py")],
        cwd=ROOT, capture_output=True, text=True, timeout=180)
    check("python3 python/num_pipeline.py 退出码 0", proc.returncode == 0,
          (proc.stderr or proc.stdout)[-500:])
    if proc.returncode != 0:
        return

    with open(PIPELINE_REPORT, encoding="utf-8") as f:
        rep = json.load(f)
    check("report.json schema", rep.get("schema") == "num-pipeline-report/v1")
    check("对账 partition_ok", rep["reconciliation"]["partition_ok"] is True,
          str(rep["reconciliation"]))
    n = rep["counts"]["records"]
    check("server+db == records",
          rep["routes"]["server_path"]["count"] + rep["routes"]["db_path"]["count"] == n)

    # 服务端 TSV：行数、表头、每条都真
    with open(SERVER_TSV, encoding="utf-8") as f:
        tsv_lines = [ln.rstrip("\n") for ln in f if ln.strip() != ""]
    header = tsv_lines[0].split("\t")
    check("server TSV 表头正确", header == ["line_no", "shape", "fnv32", "raw"], str(header))
    server_rows = tsv_lines[1:]
    check("server TSV 数据行数 == report server count",
          len(server_rows) == rep["routes"]["server_path"]["count"],
          "%d vs %d" % (len(server_rows), rep["routes"]["server_path"]["count"]))
    bad_server = 0
    server_nos = []
    for ln in server_rows:
        no, shape, fnv, raw = ln.split("\t")
        server_nos.append(int(no))
        if not numdata.oracle_is_number(raw):
            bad_server += 1
    check("服务端路径每条记录都通过独立预言机", bad_server == 0, "bad=%d" % bad_server)
    with open(REPORT, "rb") as f:
        _v_all, _l_all, _st_all, _n_all = numcheck.classify_lines_ex(f.read())
    expected_server_nos = [i + 1 for i in range(n) if _v_all[i]]
    check("服务端行号恰为全部判真行号", server_nos == expected_server_nos,
          "tsv=%d 行 expected=%d 行" % (len(server_nos), len(expected_server_nos)))

    # SQLite 入库：行数、每条都假、原因非空、meta 报表存在
    conn = sqlite3.connect(DB_PATH)
    cur = conn.cursor()
    db_n = cur.execute("SELECT COUNT(*) FROM ingest_records").fetchone()[0]
    check("SQLite ingest_records 行数 == db route count",
          db_n == rep["routes"]["db_path"]["count"], "%d vs %d" %
          (db_n, rep["routes"]["db_path"]["count"]))
    bad_db = cur.execute(
        "SELECT COUNT(*) FROM ingest_records WHERE reason IS NULL OR reason=''").fetchone()[0]
    check("入库每行都有原因标签", bad_db == 0)
    oracle_bad_in_db = 0
    for (raw,) in cur.execute("SELECT raw FROM ingest_records"):
        if numdata.oracle_is_number(raw):
            oracle_bad_in_db += 1
    check("入库路径每条记录都被独立预言机判假", oracle_bad_in_db == 0,
          "bad=%d" % oracle_bad_in_db)
    meta = dict(cur.execute("SELECT key,value FROM pipeline_report").fetchall())
    check("pipeline_report 表存有 report JSON", "report" in meta and
          json.loads(meta["report"])["reconciliation"]["partition_ok"] is True)
    # 幂等：再跑一次 CLI，行数不变（INSERT OR REPLACE）
    proc2 = subprocess.run(
        [sys.executable, os.path.join(ROOT, "python", "num_pipeline.py")],
        cwd=ROOT, capture_output=True, text=True, timeout=180)
    db_n2 = sqlite3.connect(DB_PATH).execute(
        "SELECT COUNT(*) FROM ingest_records").fetchone()[0]
    check("管道重复运行幂等（退出 0 且行数不变）",
          proc2.returncode == 0 and db_n2 == db_n, "rc=%d n=%d/%d" %
          (proc2.returncode, db_n2, db_n))
    conn.close()

    # 自定义小文件：CRLF / 空行 / 无结尾换行 / JSON 上报
    with tempfile.TemporaryDirectory() as td:
        custom = os.path.join(td, "custom.txt")
        with open(custom, "wb") as f:
            f.write(b"+123\r\n3.14\r\n\r\nabc\r\n-1.5\nno-newline")
        dbc = os.path.join(td, "c.db")
        srv = os.path.join(td, "server.tsv")
        repj = os.path.join(td, "report.json")
        r = num_pipeline.run_pipeline(custom, dbc, srv, repj, verbose=False)
        # 行：+123(真) 3.14(真) ""(假) abc(假) -1.5(真) no-newline(假) => 3/3
        check("自定义 CRLF/空行/无尾换行 管道计数 3 真 3 假",
              r["counts"]["records"] == 6 and r["counts"]["valid"] == 3 and
              r["counts"]["invalid"] == 3 and r["counts"]["empty"] == 1 and
              r["reconciliation"]["partition_ok"], str(r["counts"]))
        with open(srv, encoding="utf-8") as f:
            srows = [ln for ln in f.read().splitlines()[1:] if ln]
        check("自定义服务端 TSV 3 行且 raw 为 +123/3.14/-1.5",
              [ln.split("\t")[3] for ln in srows] == ["+123", "3.14", "-1.5"],
              str(srows))
        c2 = sqlite3.connect(dbc)
        raws = [x[0] for x in c2.execute("SELECT raw FROM ingest_records ORDER BY line_no")]
        check("自定义入库 raw 为空串/abc/no-newline（CR 已剥除）",
              raws == ["", "abc", "no-newline"], str(raws))
        c2.close()

        jpath = os.path.join(td, "report.json")
        with open(jpath, "w", encoding="utf-8") as f:
            json.dump({"records": ["1", "-2", ".", "x"]}, f)
        rj = num_pipeline.run_pipeline(jpath, os.path.join(td, "j.db"),
                                        os.path.join(td, "j.tsv"),
                                        os.path.join(td, "jr.json"), verbose=False)
        check("JSON 上报（records 列表）管道 2 真 2 假",
              rj["counts"]["valid"] == 2 and rj["counts"]["invalid"] == 2,
              str(rj["counts"]))


# ---------- [E] SLA 性能门禁（bench 子进程产出 JSON） ----------
def test_sla_bench():
    print("[E] 性能 SLA：运行 bench/bench_numcheck.py（C 门禁 + Python ctypes 1M + 50×）")
    proc = subprocess.run(
        [sys.executable, os.path.join(ROOT, "bench", "bench_numcheck.py")],
        cwd=ROOT, capture_output=True, text=True, timeout=420)
    if proc.returncode != 0:
        print(proc.stdout[-3000:])
        print(proc.stderr[-2000:])
    check("bench_numcheck.py 退出码 0（全部门禁通过）", proc.returncode == 0,
          "rc=%d" % proc.returncode)
    if os.path.exists(BENCH_JSON):
        with open(BENCH_JSON, encoding="utf-8") as f:
            bj = json.load(f)
        check("bench JSON all_pass=true", bj.get("all_pass") is True,
              str(bj.get("gates")))
        cm = bj.get("c_bench_metrics", {})
        check("C 单次最佳 <= 20 ns（实测 %.2f ns）" % cm.get("single_avg_ns", -1),
              float(cm.get("single_avg_ns", 1e9)) <= 20.0)
        check("C 1M 批量最佳 <= 20 ms（实测 %.2f ms）" % cm.get("batch1m_best_ms", -1),
              float(cm.get("batch1m_best_ms", 1e9)) <= 20.0)
        pb = bj.get("python_ctypes_batch_1m", {})
        check("Python ctypes 1M 批量最佳 <= 20 ms（实测 %.2f ms）" % pb.get("best_ms", -1),
              float(pb.get("best_ms", 1e9)) <= 20.0 and pb.get("oracle_match") is True)
        check("相对 Python 旧判定加速 >= 50×（实测 %.1f×）" % bj.get("speedup_py_vs_c_native_x", -1),
              float(bj.get("speedup_py_vs_c_native_x", 0)) >= 50.0)
        print("    关键数字：C single=%.2f ns hot=%.2f ns；C batch1m=%.2f ms；"
              "Py ctypes batch=%.2f ms；Py 旧判定=%.0f ns；加速=%.1f×"
              % (float(cm.get("single_avg_ns", -1)),
                 float(cm.get("single_hot60_ns", -1)),
                 float(cm.get("batch1m_best_ms", -1)),
                 float(pb.get("best_ms", -1)),
                 float(bj.get("python_baseline_ns", {}).get("char_loop", -1)),
                 float(bj.get("speedup_py_vs_c_native_x", -1))))
    else:
        check("artifacts/numcheck_bench.json 存在", False)


def main():
    print("=" * 76)
    print("numcheck 验收：数字判定快核 + 上报文件两路管道（C AVX2 + ctypes）")
    print("库：%s" % numcheck._LIB_PATH)
    print("=" * 76)
    manifest = ensure_report()
    test_named()
    test_oracle_fuzz()
    test_batch_report(manifest)
    test_pipeline_e2e()
    test_sla_bench()
    print("=" * 76)
    if FAILS:
        print("验收未通过：%d 项失败 -> %s" % (len(FAILS), "；".join(FAILS[:20])))
        sys.exit(1)
    print("全部验收通过：正确性（符号/小数点/空串/字母）、差分零分歧、")
    print("单次 <=20ns、1M <=20ms、加速 >=50×、两路管道与报表对账成立。")
    sys.exit(0)


if __name__ == "__main__":
    main()
