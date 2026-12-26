# W7 · SQLite WAL 百万点基线

[基准源码 2b8704c](https://github.com/song-leaf724/IndustrialMonitor/tree/2b8704c395f79ab279a68dc060d1ec835d2266d7/apps/bench) 使用监控端同一套 `SampleStore` 实现。两端在同一台 Intel Core i7-14650HX 上依次运行。Windows 使用本地 NTFS，WSL2 使用 Ubuntu 22.04 的原生 ext4。两端的 Qt、SQLite、编译器和文件系统不同，后续对比分块存储时应分别使用同一平台的基线。

## 实测结果

两端各跑 3 轮，每轮重开后逐字段核对 1,000,000 点，全部通过。共记录 12,000 次批量提交和 1,200 次范围查询。根据原始计时重新计算的 P50、P95 与汇总一致。Release 回归测试在 Windows 通过 11 组，在 WSL2 通过 12 组（含 Linux 代理回环）。

| 指标（三轮中位数） | Windows / NTFS | WSL2 / ext4 |
|---|---:|---:|
| 已提交吞吐（点/秒） | 26,837 | 55,830 |
| 写入 100 万点（秒） | 37.26 | 17.91 |
| 批次提交 P95（ms） | 34.961 | 17.747 |
| 单测点 60 秒查询 P50 / P95（ms） | 0.555 / 0.869 | 0.207 / 0.310 |
| 16 测点 60 秒查询 P50 / P95（ms） | 3.838 / 4.434 | 1.763 / 1.892 |
| 只读重开至首次读取（ms） | 4.578 | 0.413 |
| 含索引与辅助文件（字节/点） | 123.13 | 123.13 |
| 进程峰值常驻内存（MiB） | 204.16 | 198.49 |

两端每轮关闭连接前的主库均为 118,603,776 字节，WAL 为 4,490,832 字节，SHM 为 32,768 字节。查询尾延迟有波动，例如 WSL2 的 16 测点查询 P95 前两轮约 1.9 ms，第三轮升至 4.47 ms。后续优化应保留多轮数据，避免用单轮最快值估算收益。

| 平台 | 逐轮结果 | 每批及每次查询耗时 | 环境和配置 |
|---|---|---|---|
| Windows | [summary.csv](windows/summary.csv) | [timings.csv](windows/timings.csv) | [environment.txt](windows/environment.txt) |
| WSL2 | [summary.csv](wsl-ext4/summary.csv) | [timings.csv](wsl-ext4/timings.csv) | [environment.txt](wsl-ext4/environment.txt) |

## 如何复现

在仓库根目录执行。需要 CMake 3.22+、Ninja、C++20、Qt 6 和 QSQLITE 驱动，完整依赖见[构建说明](../../README.md#快速运行)。`--output` 指向被测卷上尚不存在的目录，父目录须已存在。每轮使用新的临时库，结束后自动清理。成功时会生成 `summary.csv`，若发生数据不符或读写错误，程序返回非零退出码。

**Windows** 使用 MSVC 2022 x64 开发者命令提示符。

```bat
set "PATH=D:\Qt\6.8.3\msvc2022_64\bin;%PATH%"
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release --target bench bench_tests
ctest --preset win-msvc-release -R bench
build-win-release\apps\bench\bench.exe --output build-win-release\w7-run
```

**WSL2** 请将仓库、构建目录和结果目录放在 Linux 用户主目录中。先确认 `findmnt` 显示 `ext4`。

```bash
cd ~/IndustrialMonitor
findmnt -n -o FSTYPE -T .
cmake --preset linux-gcc-release
cmake --build --preset linux-gcc-release --target bench bench_tests -j4
ctest --preset linux-gcc-release -R bench
./build-linux-release/apps/bench/bench --output build-linux-release/w7-run
```

默认参数为 `--samples 1000000 --batch 500 --rounds 3 --queries 100`。快速检查可以改用 `--samples 8193 --rounds 1 --queries 5`，其中最后一批不足 500 点。

## 测量与校验方法

- **固定输入**　[生成器](../../apps/bench/workload.cpp) 使用种子 724 的 `std::mt19937`，按固定整数运算生成样本值和质量码。两个设备各 8 个测点，每秒一帧，从帧号 100 起每逢 100 的倍数沿用上一帧时间戳，保留同一测点同毫秒的多个值。身份以 `(run_id, seq)` 区分。
- **写入**　预热 50,000 点，再测 3 轮。每轮从建表完成后开始，用 2,000 次同步 `appendBatch` 写入，至 `flush` 返回截止。吞吐为提交行数除以总写入秒数。批次延迟只计一次 `appendBatch`，包含执行 SQL 与提交事务，未计生成样本、网络采集或队列等待。
- **空间**　写入完成、关闭连接前统计主库（含索引）、WAL、SHM 及存在的 journal 文件逻辑字节数之和。峰值内存取进程自启动以来的最高常驻集，包含百万点输入、Qt 和校验缓冲。
- **重开**　正常关闭写连接并销毁实例，用新的只读实例打开库，计时至首条限量查询返回。未重启操作系统，未清空系统缓存。进程强杀和尾块截断将在 W9 验证。
- **范围查询**　每轮先校验边界并各预热 3 次，再执行 100 对 60 秒查询，每对在同一时间窗内分别查一个测点和全部 16 个测点。交替先后顺序。使用单调时钟测量 `queryRange` 返回完整向量所需时间，内存对照在计时结束后进行。
- **一致性**　内存参考用两次二分查找确定 `[start_ms, end_ms)`，结果按时间、运行 ID、无符号序号升序排列。覆盖空区间、重复时间戳、节点筛选和最新 N 条。计时后再分段扫描全部数据，分段时保留同一时间戳下的完整记录，每段最多多读一条以检测意外增行。逐行比较标识、时间、数值、质量码和元数据。
- **分位数**　对每轮的耗时从小到大排序，P95 取第 `ceil(0.95 × N)` 项，序号从 1 开始。对三轮的同一指标再取中位数。原始 CSV 的 `index` 为该轮、该类操作从 1 开始的序号。
