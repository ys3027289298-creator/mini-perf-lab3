# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test
make bench
```

`p3_levenshtein` 是这条链路上收紧过的实现：每次调用只封送两个串、只申请一块
`min(n,m)+1` 的滚动行、返回前释放；`make test` 与逐格填表逐条对账，
`make bench` 按 1000–10000 逐档印时间和堆增量（1000 字 ≤ 3 ms，10000 字 ≤ 300 ms，
算完堆增量回落为 0）。
