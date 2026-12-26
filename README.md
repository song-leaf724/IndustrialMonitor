# IndustrialMonitor · GPU / Linux 实时遥测

用一个 Windows 或 Linux 桌面窗口，同时观察 Linux 主机、NVIDIA GPU 和 Modbus TCP 设备。选择节点、设备和指标即可查看最近 60 秒的变化。断线时保留最后的有效值，标记过期，并在曲线上留出缺口。

**v1.0 · W10**　[三分钟演示](docs/w10/demo.mp4) · [Windows 发布包构建与运行](docs/windows_release.md) · [性能报告与原始数据](docs/w10/README.md) · [Linux 代理部署](docs/a100_deploy.md)

**v0.4 · W9** 监控端和 `bench` 现可选择 SQLite 或 IMC1 分块文件。分块存储支持时间索引、只读快照和写进程异常退出后的恢复。[切换方法与验收记录](docs/w9_storage.md)

**v0.3 · W1～W6** 已支持 GPU 过热、显存占用过高和疑似训练空转告警。点击告警可查看触发前后各 30 秒的曲线，按节点、测点和时间筛选原始样本并导出 CSV。[A100 免 root 部署与 SSH 隧道](docs/a100_deploy.md)

**W7 · 存储基准** 新增独立命令行工具 [bench](apps/bench)，可复现 SQLite WAL 百万点写入、重开校验与范围查询。[实测数据与复现步骤](docs/w7/README.md)

**W8 · 二进制分块存储** 已实现按测点分块、批次提交、CRC32 校验和顺序读回。Windows 与 WSL2 可互读同一份百万点文件。[文件格式和验证步骤](docs/w8_chunk_format.md)

![Windows 监控端显示 WSL2 中 RTX 4050 的功耗、温度、利用率和显存](docs/w4_dashboard.png)

截图来自 Windows Qt 客户端与 WSL2 的跨系统联调。GPU 0 为本机 RTX 4050，测试时另加 3 张模拟卡和 1 个 Modbus 回环设备。[W3～W4 验收记录](docs/w3_w4_verification.md) · [W2 通信日志](docs/w2_modbus_log.md) · [完整开发计划](工业设备监控系统_12周开发计划.md)

## 快速运行

以下命令均从仓库根目录执行。Linux 代理可以独立构建。只体验界面时，直接构建监控端并使用 `--source mock` 即可。

### 1. 在 Linux 或 WSL2 启动代理

需要 CMake 3.22+ 和支持 C++20 的编译器。无需 Qt、Docker 或 root。主机指标来自 `/proc`，真实 GPU 指标需要可运行的 `nvidia-smi`。缺少 GPU 时仍可查看主机指标、使用模拟卡。

```bash
cmake -S apps/node_agent -B build-agent -DCMAKE_BUILD_TYPE=Release
cmake --build build-agent -j
./build-agent/node_agent --simulate-gpus 3
```

代理默认监听 `127.0.0.1:19090`，每 1000 ms 更新一次快照。`--simulate-gpus N` 在真实卡之后追加 N 张模拟卡，省略时只采集真实设备。可通过 `--host`、`--port`、`--interval-ms` 调整监听和采样设置。

远程使用时建议保留回环监听，通过 SSH 转发端口。遥测协议本身不含身份验证和加密。

```bash
ssh -N -L 19090:127.0.0.1:19090 user@server
```

### 2. 在 Windows 构建并连接

在 MSVC 2022 x64 开发者命令提示符中执行。需要 Ninja 和 Qt 6.2+，包括 Widgets、Network、SerialBus、Sql、Concurrent、Test 和 QSQLITE 驱动。预设使用 Qt 6.8.3，如安装位置不同，同步调整 PATH 与 CMAKE_PREFIX_PATH。

```bat
set "PATH=D:\Qt\6.8.3\msvc2022_64\bin;%PATH%"
cmake --preset win-msvc-debug -DCMAKE_PREFIX_PATH=D:/Qt/6.8.3/msvc2022_64
cmake --build --preset win-msvc-debug
ctest --preset win-msvc-debug --output-on-failure
build-win-debug\apps\monitor\monitor.exe --source node
```

从 W2 升级时如遇增量构建异常，可执行 `cmake --build --preset win-msvc-debug --clean-first` 后重测。

### 3. 切换数据源

| 场景 | 监控端参数 |
|---|---|
| 本地 GPU / Linux 代理 | `--source node` |
| 自定义单节点端口 | `--source node --host 127.0.0.1 --port 19091` |
| 无设备演示 | `--source mock` |
| W2 单电机 | 不传参数，或 `--source modbus` |
| 同时接入 GPU 和电机 | `--config configs/demo_mixed.json` |

多节点配置参考 [demo_mixed.json](configs/demo_mixed.json)。每个设备使用唯一的 `device_id`。`protocol: "node"` 直接发现遥测指标，`protocol: "modbus"` 使用 `points` 寄存器映射。省略协议时兼容原有 Modbus 配置。单节点命令行覆盖参数不适用于多节点配置。

要演示混合采集，在代理运行期间另开终端启动模拟器，再启动监控端。

```bat
build-win-debug\apps\simulator\simulator.exe --mode wave
build-win-debug\apps\monitor\monitor.exe --config configs/demo_mixed.json --log-stdout
```

### 4. 在 Linux 构建完整工程

安装 Qt 模块与 Ninja 后，可直接构建监控端、代理、模拟器和测试。Python 3 可用时会自动注册代理回环测试。

```bash
cmake --preset linux-gcc-debug
cmake --build --preset linux-gcc-debug -j4
ctest --preset linux-gcc-debug --output-on-failure
./build-linux-debug/apps/monitor/monitor --source node
```

## W5 · 持久化与历史记录

监控端默认将 `monitor.db` 写入当前用户的应用数据目录（Qt `AppLocalDataLocation`），`--source mock` 默认使用单独的 `demo.db`。实际路径显示在启动日志和「历史记录」按钮的悬浮提示中。需要指定文件时使用 `--db`，父目录须已存在。只使用内存时加 `--no-storage`，两项互斥。

在仓库根目录连续运行下面两条命令。第一次退出时会排空队列，第二次可在「历史记录」中输入 `M01.temp` 查看两次运行的样本。留空查询全部指标，按时间倒序显示最新 200 条。Linux 代理的测点 ID 带节点前缀，例如混合配置中的 `WSL.gpu0.temp` 和单节点模式下的 `local.gpu0.temp`。

```bat
build-win-debug\apps\monitor\monitor.exe --source mock --db build-win-debug\demo.db --log-stdout --auto-quit-ms 3000
build-win-debug\apps\monitor\monitor.exe --source mock --db build-win-debug\demo.db
```

- 默认后端的写线程使用独立 SQLite 连接、WAL 和 `synchronous=FULL`。队列满 500 点或首条等待达到 200 ms 时提交，每次事务最多 500 点。退出时先停止采集，再排空队列、关闭连接并等待线程结束。
- 队列容量 50,000 点，在途点另计。达到 40,000 点时界面警告。剩余空间不足时整批拒收并累计拒收数，实时曲线继续更新。写入失败会停止后续写入，显示原因和失败计数。退出码 1 表示启动失败，2 表示历史写入异常或发生拒收。
- 样本按 `(run_id, seq)` 去重。断线时只标记过期，不把旧值重复写入历史。当前未启用自动清理，需留意磁盘空间。告警事件单独写入 `alarms` 表，连接事件表仍为预留。

[W5 验收记录](docs/w5_storage.md) · [存储接口](src/storage/include/industrial/storage/sample_store.h)

## W6 · 告警与回溯

使用 `--source node` 或包含 Linux 代理的混合配置。每个节点的每张 GPU 独立计时。显存占比为已用显存除以总显存。

| 规则 | 连续满足后触发 | 连续满足后恢复 | 回溯曲线 |
|---|---|---|---|
| GPU 过热 | 温度 ≥ 80 ℃，3 秒 | 温度 ≤ 75 ℃，5 秒 | 温度（℃） |
| 显存 OOM 预警 | 显存占比 ≥ 92%，3 秒 | 显存占比 ≤ 85%，5 秒 | 已用显存（GiB） |
| 疑似训练空转 | 显存占比 ≥ 80% 且 GPU 利用率为 0%，10 秒 | 上述组合条件不再成立，5 秒 | GPU 利用率（%） |

[告警引擎](src/alarms/src/alarm_engine.cpp) 用单调时钟判断持续时长，在首个满足持续时间的样本上记录触发时间。状态依次为正常、等待触发、报警中和等待恢复。阈值抖动会重置相应的等待计时。显存和空转预警只能提示风险，实际原因需要结合训练日志判断。

1. 点击顶部「告警记录」查看最近 500 条事件及仍在报警的更早事件。峰值从触发时开始统计，显存和空转规则都记录显存占比峰值。「确认告警」只记录首次确认时间，采集和恢复判断继续进行。
2. 选择一条事件，曲线中线标出触发时刻。新告警可能还没有完整的后 30 秒，稍后点击「刷新曲线」读取已提交样本。点击「查看原始样本」会带入该测点与时间范围。
3. 「历史记录」可按完整节点 ID、完整测点 ID 和本地时间区间 `[开始, 结束)` 组合筛选。表格仅显示最新 200 条。「导出 CSV」按时间升序流式写入全部匹配记录，包含 UTC 毫秒时间戳、原始数值、质量码、运行 ID 和序号。取消或失败会保留原目标文件。

采样失败、断开连接或缺少规则所需字段时，相关计时清零，正在报警的事件以「数据中断」结束。重启后，异常退出遗留的未结束事件标为「历史未结束」，不计入本次活动告警。`--no-storage` 模式仍能查看并确认本次告警，关闭后记录丢失，历史回溯和 CSV 不可用。

## 可复现的故障场景

在 **node_agent 终端**输入命令。GPU 索引从 0 开始。故障注入只改代理返回的数值，不操作 GPU 硬件或训练进程。

| 命令 | 可观察结果 |
|---|---|
| `overheat 1` | GPU 1 的温度变为 95 ℃ |
| `high-vram 1` | 已用显存变为总量的 99% |
| `idle 1` | 利用率变为 0%，显存占用为 85% |
| `clear 1` / `clear` | 恢复指定 GPU / 全部 GPU |
| `drop` / `resume` | 断开客户端并关闭监听 / 恢复监听 |
| `quit` | 停止代理 |

例如有一张真实卡且追加三张模拟卡时，在代理完成首次采样后依次输入 `overheat 1`、`high-vram 2`、`idle 3`。保持约 14 秒，确认出现三条告警后输入 `clear`，再等约 7 秒查看恢复时间。没有真实卡时使用索引 0、1、2。

监控端的「暂停绘图」仅冻结当前曲线。实时读数与采集总计继续更新。「断开连接」会停止所选节点并取消自动重连。通信异常时该节点独立重试，其他节点继续采集。

## W7 · SQLite WAL 百万点基准

[bench](apps/bench) 直接调用 `SampleStore`，以固定种子生成两台设备共 16 个测点的数据。每轮按 500 点一批写入 100 万点，正常关闭后重新打开，逐字段核对全部样本。两端共 6 轮全部通过。

| Release，三轮中位数 | 写入（点/秒） | 批次提交 P95 | 单测点查询 P95 | 16 测点查询 P95 |
|---|---:|---:|---:|---:|
| Windows / NTFS | 26,837 | 34.961 ms | 0.869 ms | 4.434 ms |
| WSL2 / ext4 | 55,830 | 17.747 ms | 0.310 ms | 1.892 ms |

每轮执行两类查询各 100 次，时间窗均为 60 秒。批次提交耗时不含网络和排队。两端工具链、SQLite 版本及文件系统均有差异，数据供同平台后续存储引擎对照使用。[复现命令、环境与原始 CSV](docs/w7/README.md)

## W8 · 二进制分块存储

[ChunkStore](src/storage/src/chunk_store.cpp) 与 SQLite 实现共用 `SampleStore` 接口。每批按测点分组，每条样本固定 29 字节。块和批次分别做 CRC32 校验。只读打开时仅返回完整批次。[双端命令与格式规范](docs/w8_chunk_format.md)

Windows 和 WSL2 分别使用 256、1024 点的块上限写入 100 万点。关闭重开后逐字段核对通过，两个平台在相同配置下生成的文件逐字节一致。构建 Release 版的 `chunk_check` 后可快速复验。

```bash
./build-linux-release/apps/bench/chunk_check --block 256 --samples 65537
```

## W9 · 时间索引与异常恢复

默认使用 `--storage sqlite`。在 Windows 上用模拟数据试用分块存储，可运行以下命令。

```bat
build-win-debug\apps\monitor\monitor.exe --source mock --storage chunk --db build-win-debug\demo.db
```

样本写入 `demo.db.imc`，告警仍写入 `demo.db`。历史查询、告警回溯和 CSV 导出读取启动时选定的样本库。切换后端不会自动迁移旧样本。

- 每个测点按块记录时间范围。前一块的结束时间不晚于后一块的起始时间时用二分查找，相等时间戳不会漏读。乱序时检查目录并只读取相交块。并发查询使用已提交批次的只读快照。
- 写入端重启时先备份并核对不完整的尾批，再截到上一个完整批次。完整批次校验失败时停止打开，保留原文件。
- 两种后端的 100 组固定查询结果一致。WSL2 强杀写入进程后，4,096 个已提交样本全部恢复，重放后共 8,192 个唯一样本。验证范围仅限进程异常退出，未覆盖掉电。[测试结果和复现步骤](docs/w9_storage.md)

## W10 · 实测与发布

100 万点写入，每批 500 点。每轮各跑 100 次单测点和 16 测点的 60 秒查询，下表取三轮中位数。

| 平台与后端 | 已提交点数/秒 | 单测点 P95（ms） | 16 测点 P95（ms） | 重开至首读（ms） | 字节/点 |
|---|---:|---:|---:|---:|---:|
| Windows · SQLite WAL | 25,754 | 1.037 | 5.110 | 5.27 | 123.13 |
| Windows · IMC1 | 632,193 | 0.112 | 2.203 | 995.67 | 31.18 |
| WSL2 · SQLite WAL | 54,643 | 0.286 | 1.942 | 0.41 | 123.13 |
| WSL2 · IMC1 | 2,275,133 | 0.025 | 0.508 | 279.08 | 31.18 |

SQLite 启用 WAL 和 `synchronous=FULL`，IMC1 使用 `QFile::flush()`，持久性保证不同。SQLite 重开更快，IMC1 占用空间较少。允许相邻块共享时间戳后，单测点查询 P95 在两个平台都下降了，Windows 多测点 P95 则有所上升。[优化前后及反序复测](docs/w10/README.md#更换执行顺序复测)

Windows 接入 WSL2 的 RTX 4050、3 张模拟卡和一个 Modbus 回环节点，连续运行两小时，停机排空后提交 308,623 点，拒收和失败均为零。另用 4 / 16 条独立连接验证了 16 / 64 个逻辑 GPU 的断线隔离。[分钟记录](docs/w10/soak.csv) · [并发测试](docs/w10/scale.txt)

## 代码与数据流

```mermaid
flowchart LR
    H["Linux /proc + nvidia-smi"] --> A["node_agent"]
    A -->|"TCP · GET + JSON 行"| C["采集线程 · 每节点独立会话"]
    M["Modbus TCP 设备 / 模拟器"] --> C
    C --> B["最新快照 + 60 秒缓存"]
    B -->|"每 50 ms 读取"| G["Qt Widgets · QPainter 曲线"]
    C --> Q["有界写队列"] --> W["批量写线程"]
    W -->|默认| DB["SQLite WAL"]
    W -->|可选| I["IMC1 分块文件"]
    C --> E["每张 GPU 独立判断告警"] --> F["告警写线程"] --> DB
    DB --> R["后台只读查询"] --> G
    I --> R
```

- [Linux 代理](apps/node_agent) 使用 POSIX 非阻塞套接字和 `poll` 服务多个客户端。GPU 查询通过独立子进程执行，超时后清理，主机采样继续。
- [采集层](src/acquisition) 处理分帧、超时和连接状态。代理客户端每次发送 `GET\n`，收到一行数值型 JSON。每连接最多一个在途请求。
- [监控服务](apps/monitor/monitor_service.cpp) 在工作线程内创建网络对象。连续 3 次采样失败或连接断开后按 1、2、4、8 秒退避，成功出数后重置。汇总层统一分配运行内样本序号。
- [曲线控件](apps/monitor/trend_chart.cpp) 按像素列保留极小值和极大值，并维持时间顺序。采集频率与实际绘图帧率分别统计。

## 里程碑

| 阶段 | 内容 | 状态 |
|---|---|---|
| W1～W2 | 跨平台构建、点表解码、Modbus TCP 和模拟器 | ✅ v0.1 |
| W3 | Linux 代理、真实 GPU 采集、多节点故障隔离和重连 | ✅ |
| W4 | 60 秒曲线、节流刷新、极值降采样和跨端验收 | ✅ v0.2 |
| W5 | SQLite WAL、背压、停机排空和跨运行历史查询 | ✅ |
| W6 | GPU 告警、前后各 30 秒回溯、原始 CSV 导出和部署指南 | ✅ v0.3 |
| W7 | Windows 与 WSL2 ext4 的百万点 SQLite WAL 基准 | ✅ |
| W8 | 二进制分块、CRC32、批次提交和跨平台往返验证 | ✅ |
| W9 | 时间索引、崩溃恢复和存储切换 | ✅ v0.4 |
| W10 | 性能对照、两小时稳态测试与 Windows 发布打包 | ✅ v1.0 |

实验室 A100 是后续部署目标，当前硬件验证使用 RTX 4050。详细任务、存储格式设计和性能验收指标见[开发计划](工业设备监控系统_12周开发计划.md)。
