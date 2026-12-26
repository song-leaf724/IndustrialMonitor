# W10 · 存储性能与稳定性验收

**结论**　如果需要快速重开、控制常驻内存，建议使用默认的 SQLite。IMC1 在这组连续写入和短窗读取中占用空间更小、查询更快，但重开时需要扫描、校验和重建目录。两种实现的持久性保证不同。分块模式的 `QFile::flush()` 不保证掉电后仍能读回，不能把吞吐差距全部归因于文件格式。

[三分钟演示](demo.mp4) · [Windows 打包与运行](../windows_release.md) · [Linux 部署](../a100_deploy.md) · [IMC1 字节布局](../w8_chunk_format.md) · [恢复步骤](../w9_storage.md)

## 百万点基准

同一台 i7-14650HX，Windows 11 使用 MSVC 19.44、Qt 6.8.3 和本机 NTFS，WSL2 Ubuntu 22.04 使用 GCC 11.4、Qt 6.2.4 和 Linux 原生 ext4。两端依次测试，每项取 **3 轮中位数**。所有计时单位均为毫秒，P95 先在每轮单独计算。前两列使用 [7b190cb](https://github.com/song-leaf724/IndustrialMonitor/commit/7b190cb98dc4be968fe1be12fb0fde3576920cc2) 的存储实现，最后一列使用 [5e70538](https://github.com/song-leaf724/IndustrialMonitor/commit/5e705381e9d3ec4908fdaedff586f15412acb5bc)。

### Windows · NTFS

| 指标 | SQLite WAL | IMC1 改动前 | IMC1 改动后 |
|---|---:|---:|---:|
| 已提交点数/秒 | 25,754 | 700,994 | 632,193 |
| 批次提交 P95 | 36.003 | 0.950 | 1.027 |
| 单测点 P50 / P95 | 0.6007 / 1.0367 | 0.0632 / 0.1177 | 0.0668 / 0.1118 |
| 16 测点 P50 / P95 | 4.0704 / 5.1104 | 1.3428 / 1.8984 | 1.4818 / 2.2030 |
| 每点字节数 | 123.13 | 31.18 | 31.18 |
| 进程峰值 RSS（MiB） | 204.25 | 247.59 | 247.57 |
| 正常重开至首读 | 5.273 | 921.830 | 995.667 |
| 每轮缺失点数 | 0 | 0 | 0 |
| 模拟采集至提交 P95（单独测量） | 212.15 | 205.17 | 204.51 |

### WSL2 · ext4

| 指标 | SQLite WAL | IMC1 改动前 | IMC1 改动后 |
|---|---:|---:|---:|
| 已提交点数/秒 | 54,643 | 2,120,428 | 2,275,133 |
| 批次提交 P95 | 18.888 | 0.308 | 0.252 |
| 单测点 P50 / P95 | 0.2093 / 0.2861 | 0.0233 / 0.0310 | 0.0213 / 0.0246 |
| 16 测点 P50 / P95 | 1.7009 / 1.9417 | 0.5080 / 0.5918 | 0.4547 / 0.5083 |
| 每点字节数 | 123.13 | 31.18 | 31.18 |
| 进程峰值 RSS（MiB） | 199.07 | 236.88 | 237.02 |
| 正常重开至首读 | 0.413 | 299.956 | 279.080 |
| 每轮缺失点数 | 0 | 0 | 0 |
| 模拟采集至提交 P95（单独测量） | 209.83 | 200.28 | 200.29 |

### 只改一个条件，为什么可以少查块

[生成器](../../apps/bench/workload.cpp) 每帧 16 点，每 100 帧让一帧沿用上一帧时间戳。每批写 500 点，每 16 批恰好跨过 500 帧。因此第 16 批末尾和第 17 批开头的同一测点时间相等。旧目录一旦看到这种相等就放弃该测点的二分查找，每次查询都遍历它的 2,000 项目录。

[新判断](../../src/storage/src/chunk_directory.cpp) 只在上一块最大时间**大于**下一块最小时间时回退。端点相等时各块最大时间仍单调不减，可以找第一个 `maxTs >= start_ms` 的块，直到 `minTs >= end_ms` 为止。这样不会漏掉查询起点上的重复时间戳。[回归测试](../../tests/chunk_store_tests.cpp) 覆盖三块共享边界、右端排除、行数限制和乱序补写。编码、CRC、提交策略、块上限和批大小均未改变。

### 更换执行顺序复测

| P95（ms） | 首测，先旧后新 | 复测，先新后旧 |
|---|---:|---:|
| Windows 单测点，旧 → 新 | 0.1177 → 0.1118 | 0.1723 → 0.1617 |
| Windows 16 测点，旧 → 新 | 1.8984 → 2.2030 | 1.9399 → 2.0324 |
| WSL2 单测点，旧 → 新 | 0.0310 → 0.0246 | 0.0382 → 0.0305 |
| WSL2 16 测点，旧 → 新 | 0.5918 → 0.5083 | 0.6215 → 0.5896 |

单测点 P95 在两端的两次实验里均下降。WSL2 首测下降约 20.6%，反序复测约 20.2%。Windows 多测点 P95 分别增加约 16.0% 和 4.8%。一个 60 秒全测点窗口通常返回 960 条记录，查目录只是总耗时的一部分，文件读取、校验、解码与排序仍保留。现有数据无法定位 Windows 回退原因。基准与长测在同一台机器上运行，系统调度和缓存会影响结果，三轮数据不足以认定写入速度的变化由索引引起。

### 测量范围

- [bench](../../apps/bench/runner.cpp) 使用 Release 构建，种子 724，预热 50,000 点，每轮 100 万点，500 点/批，IMC1 每个测点每块最多 256 点。关闭重开后，每轮各执行 100 次单测点和 16 测点的 60 秒查询，与内存参考比较，再逐行核对全部数据。主试验 18 轮，加上反序复测 12 轮，共核对 3,000 万点。
- 批次提交只计 `appendBatch`，总写入时间包括最后的刷新。SQLite 使用 WAL 和 `synchronous=FULL`，空间按关闭连接前主库（含索引）与 WAL、SHM 等文件的逻辑长度求和。IMC1 计入锁文件。RSS 包括输入和校验缓冲。重开指正常关闭后只读打开并取首行，没有清系统缓存。
- [queue_latency](../../apps/bench/queue_latency.cpp) 另用真实 `StorageWriter`，以单调时钟从模拟采集完成、准备入队计到整帧最后一个点提交返回。每 50 ms 送 16 点，预热 40 帧，三轮各 200 帧。等定时批次完成后才停机。常规负载很难在 200 ms 内攒够 500 点，等待组批主导了端到端延迟。这里未计硬件采样和网络往返。
- 另在 WSL2 ext4 重跑 [SIGKILL 用例](../../apps/bench/chunk_crash_check.cpp)，写进程中断后恢复 4,096 个已提交点、隔离 4,096 字节残尾，重放后共 8,192 个唯一样本。此用例只验证异常恢复的正确性，表内正常重开时间不能用作崩溃恢复耗时。

## 原始记录与复现

| 平台 | SQLite | IMC1 旧版 | IMC1 新版 | 反序复测 |
|---|---|---|---|---|
| Windows | [sqlite](windows/sqlite) | [before](windows/before) | [after](windows/after) | [reverse](windows/reverse) |
| WSL2 | [sqlite](wsl-ext4/sqlite) | [before](wsl-ext4/before) | [after](wsl-ext4/after) | [reverse](wsl-ext4/reverse) |

各目录含 `environment.txt`、`summary.csv` 和逐次 `timings.csv`。首测目录的 `queue/` 另存模拟采集时刻和提交时刻。仓库根目录运行下列命令可用 Python 3 标准库重算计数、吞吐、空间与分位数，检查环境和长测记录。

```bash
python -X utf8 scripts/verify_w10.py --soak docs/w10/soak.csv
```

要重新跑实验，可使用下列命令建立两个独立源码目录。实验工具使用当前版本，旧版只替换为索引修改前的实现。Windows 在 MSVC 开发环境中将 `linux-gcc-release` 换为 `win-msvc-release`，将 `build-linux-release` 换为 `build-win-release`，确保 Qt 的 bin 目录已加入 PATH。WSL 先在 ext4 上克隆仓库。

```bash
git worktree add --detach ../im-before v1.0
git worktree add --detach ../im-after v1.0
git -C ../im-before restore --source=7b190cb -- src/storage/src/chunk_directory.cpp
```

分别在两个目录运行以下命令。前后版本使用相同的编译器和预设。每次运行需要全新的输出目录。SQLite 基线只需在旧版跑一次。反序复测在新版、旧版依次重跑分块基准，改用 `--output reverse`。

```bash
cmake --preset linux-gcc-release
cmake --build --preset linux-gcc-release --target bench queue_latency -j4
./build-linux-release/apps/bench/bench --storage sqlite --output sqlite
./build-linux-release/apps/bench/queue_latency --storage sqlite --output sqlite/queue
./build-linux-release/apps/bench/bench --storage chunk --output chunk
./build-linux-release/apps/bench/queue_latency --storage chunk --output chunk/queue
```

## 真实遥测、故障隔离和稳态

[监控集成测试](../../tests/monitor_tests.cpp) 使用 Windows 原生隐藏窗口，连接 WSL2 上的同一台 `node_agent`。主机数据来自 `/proc`，GPU 0 是本机 RTX 4050 Laptop，另外三张卡由代理模拟。未在 A100 实机上测量。

- **并发与故障**　[原始计数](scale.txt) 覆盖 4 和 16 条独立 TCP 会话，每条读取 4 张卡，合计 16 和 64 个逻辑 GPU。单独断开第一条会话，其余每条至少新收 5 批，界面分别新增 10 和 11 帧。恢复监听后断开的节点再次采集至少 5 批。这验证的是单代理多连接的短时行为，不能推算 64 张物理卡的吞吐。
- **两小时稳态**　[分钟记录](soak.csv) 使用默认 SQLite 后端，主机每秒采集，Modbus TCP 回环每 200 ms 采集。第 4 秒断开电机、第 34 秒恢复监听，第 44 秒检查数据已恢复。期间暂停绘图 5 秒，之后轮换节点、指标并缩放窗口。每 10 秒断言代理新收数据，每分钟采集进程工作集和队列深度，最后停止生产并排空。分钟采样不能反映两次采样之间的瞬时峰值。
- **实测结果**　共收到 165,391 个代理样本和 143,232 个电机样本。停机后累计提交 308,623 点，待写、拒收、失败均为 0。120 次分钟采样中，队列最多 27 点，工作集范围 39.348～52.711 MiB。首末 15 分钟中位数分别为 39.961 和 41.137 MiB，增加 1.176 MiB。前期工作集回落，后半段有小幅上升，单次两小时数据不能排除长期缓慢增长。

先在 WSL2 运行 `./build-linux-release/apps/node_agent/node_agent --simulate-gpus 3 --port 19110`。再在 Windows 的 Release 构建目录使用 PowerShell 执行下列命令，确保 Qt bin 已在 PATH。CSV 路径必须尚不存在。

```powershell
$env:QT_QPA_PLATFORM = 'windows'
$env:MONITOR_SCALE_PORT = '19110'
.\tests\monitor_tests.exe liveScale
$env:QTEST_FUNCTION_TIMEOUT = '7600000'
$env:MONITOR_AGENT_PORT = '19110'
$env:MONITOR_SOAK_SECONDS = '7200'
$env:MONITOR_SOAK_CSV = 'soak.csv'
.\tests\monitor_tests.exe liveDashboard
```

## 回归与交付

Windows Release 全量测试 15/15，WSL2 Release 全量测试 17/17。WSL 首次全量运行有一次分块后端告警曲线断言失败，单项重试通过。增加断言诊断信息后两端全量通过，额外连续重跑监控测试 Windows 3 次、WSL2 4 次均通过。尚未确认首次失败原因。核心与存储的 ASan + UBSan 和 TSan 各通过 7/7。TSan 沿用 [W9 的过滤范围](../w9_storage.md#内存与线程检查)，忽略未插桩的系统库。

[打包脚本](../../scripts/package_windows.ps1) 用 `windeployqt` 收集 Qt 运行库，在隔离开发环境路径后检查可执行文件，并在两种后端各跑一次模拟采集。解压至含空格的路径后核对了 ZIP 的 SHA-256，默认配置下 SQLite 写入 60 点、IMC1 写入 64 点，均正常排空，另用打包的 bench 校验 8,193 点。验收环境为开发机，未在全新 Windows 虚拟机上测试。[演示](demo.mp4) 记录实际 Qt 窗口，过热故障注入模拟卡，电机使用本机回环。末尾表格为本次实测结果。
