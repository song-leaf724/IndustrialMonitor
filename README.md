# GPU / Linux 算力节点实时遥测、告警与轻量时序存储系统

**个人开发计划 · C++20 / Qt 6 / Windows + WSL2（可免 root 部署至实验室 A100 服务器）· 兼容 Modbus TCP · 10 周精简主线（W6 可交付）**

面向实验室 Linux 多卡 GPU 服务器跑 LLM 训练/评估时的真实痛点（无 root 权限不便部署 Prometheus + Grafana、终端关闭即丢历史、半夜显存 OOM / 过热降频 / 多卡死锁空转难回溯），构建一套**零依赖、免 root、可跨系统实时监控与历史回溯**的遥测与轻量时序存储系统：

- **开发期即真数据**：本地 WSL2 直接采集真实 Linux `/proc`（CPU / 内存 / 负载）与 `/usr/lib/wsl/lib/nvidia-smi`（实测已读通 RTX 4050 温度/利用率/显存/功耗），同时保留模拟多卡与故障注入模式用于边界压测。
- **零改动迁往 A100**：新增纯 C++20、零 Qt 依赖的 `apps/node_agent`，编译为单二进制即可免 root 放到实验室 Linux 多卡 A100 服务器运行，通过 `ssh -L` 端口转发直连本地监控端。
- **不浪费 W1～W2 积累，保留核心存储壁垒**：完整复用 `industrial_core`、`industrial_acquisition`（Modbus TCP 协议插件与回环测试）与解耦 UI，并完整保留 **W7～W9 自研二进制分块时序存储 vs SQLite WAL** 的 100 万点量化对比与崩溃恢复。

> **当前进度：W1～W2 已完成（`v0.1`）** — 已跑通 Windows MSVC 2022（Qt 6.8.3）+ WSL2 Ubuntu 22.04（GCC 11.4 / Qt 6.2.4）双轨构建、`core_tests` 与 `modbus_tests` 回环测试，以及 **WSL `simulator` ↔ Windows `monitor`** 跨系统通信与断线检测。实测日志见 [docs/w2_modbus_log.md](docs/w2_modbus_log.md)，完整计划文件见 [工业设备监控系统_12周开发计划.md](工业设备监控系统_12周开发计划.md)。**下一步 W3** 将引入纯 C++20 零依赖的 `apps/node_agent`（真实 `/proc` + GPU 遥测，直接适配实验室 A100 服务器）。

<details>
<summary><b>展开查看：当前快速构建与运行命令（v0.1：Windows / WSL2 / 跨系统联调）</b></summary>

### 当前已实现模块（`v0.1`）

- `industrial_core`：JSON 点表配置加载/校验、Modbus 保持寄存器解码（仅依赖 `Qt6::Core`）。
- `industrial_acquisition`：基于 `QModbusTcpClient` 的异步轮询客户端（单设备同刻最多 1 个在途请求、超时/异常处理、`QModbusReply` 安全清理、通信日志与手动重连）。
- `simulator`：基于 `QModbusTcpServer` 的独立模拟器（W3 起保留为 Modbus 兼容测试桩），支持波动/固定/升温模式、负温度原始值、绑定地址/端口覆盖及交互式故障命令。
- `monitor`：默认连接真实 Modbus TCP（支持 `--source mock` 退回内存源），断开/超时保留最后有效值并标为 `Stale（已过期）`，内置通信日志面板与手动连接/断开按钮。
- `core_tests` & `modbus_tests`：覆盖解码、配置校验、真实回环正负温度读取、断线检测与手动重连。

### Windows 构建与测试

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "PATH=D:\Qt\6.8.3\msvc2022_64\bin;%PATH%"

cmake --preset win-msvc-debug
cmake --build --preset win-msvc-debug
ctest --preset win-msvc-debug --output-on-failure
```

启动双进程联调（开两个终端）：

```bat
build-win-debug\apps\simulator\simulator.exe --mode wave
build-win-debug\apps\monitor\monitor.exe
```

### WSL2 Linux 构建、ASan 体检与跨系统联调

```bash
git clone /mnt/d/IndustrialMonitor ~/IndustrialMonitor
cd ~/IndustrialMonitor

cmake --preset linux-gcc-debug
cmake --build --preset linux-gcc-debug
ctest --preset linux-gcc-debug --output-on-failure

# ASan + UBSan 体检（Qt 6.2.4 libQt6SerialBus 内部存在已知 LSan 108B 提示，见 docs/w2_modbus_log.md）
cmake --preset linux-gcc-asan
cmake --build --preset linux-gcc-asan --target core_tests modbus_tests
ASAN_OPTIONS=detect_leaks=0 ctest --preset linux-gcc-asan --output-on-failure
```

**WSL 模拟器 ↔ Windows 监控端跨系统联调**：

```bash
# WSL 端启动模拟器
~/IndustrialMonitor/build-linux-debug/apps/simulator/simulator --host 0.0.0.0 --port 15020 --mode wave
```

```powershell
# Windows 端启动监控客户端
$env:Path = "D:\Qt\6.8.3\msvc2022_64\bin;" + $env:Path
D:\IndustrialMonitor\build-win-debug\apps\monitor\monitor.exe --host 127.0.0.1 --port 15020
```

**模拟器交互命令**：`heat <C>` | `normal` | `fixed <r0> <r1> <r2> <r3>` | `drop` | `resume` | `status` | `quit`

</details>

---

## 1. 交付节点（10 周精简主线）

| 周次 | 状态 | 当周结束时能演示什么 | 核心成果 |
|---|---|---|---|
| W1 | ✅ | Windows + WSL 双端 CMake 构建与 `ctest` 跑通；主窗口显示假数据 | 可跨平台构建工程、点表解码单测、双端环境验证 |
| W2 | ✅ | 独立 Modbus TCP 模拟器与监控端通信，WSL ↔ Windows 跨端联调 | `v0.1`、点表、成功/断开通信日志（保留为兼容协议插件） |
| W3 | ⬜ | `node_agent` 采集本机 WSL 真实 `/proc` + RTX 4050 指标；单事件循环管多节点/多卡并退避重连 | 纯 C++20 零依赖 `node_agent`、独立采集线程、故障隔离、WSL `ASan/TSan` 体检 |
| W4 | ⬜ | 选中节点/GPU 查看 60 秒实时曲线（20 Hz 节流 + 极值降采样），拖动不卡采集 | `v0.2`、自定义 `QPainter` 曲线、采集/刷新/队列统计 |
| W5 | ⬜ | 重启监控端可查历史遥测，满队列时明确背压拒收 | `SampleStore` 接口、SQLite WAL 批量写、10 万点核对 |
| W6 | ⬜ | GPU 过热 / 显存 OOM / 训练卡死四态滞回告警 + 告警前后 30 秒回看 + CSV 导出 | `v0.3`（**可免 root 部署至实验室 A100 的首个完整版**） |
| W7 | ⬜ | `bench` 在 Windows 与 WSL (`ext4`) 跑完 100 万点 SQLite 基线 | 基准工具、内存参考实现、原始基线 CSV |
| W8 | ⬜ | 采样批次写入自定义二进制分块文件并完整顺序读回 | 文件格式规范、固定宽度编码、CRC32、往返测试 |
| W9 | ⬜ | 块目录二分查询、崩溃尾块隔离恢复、双存储配置切换对照 | `v0.4`、尾块截断 / `kill -9` 恢复测试、WSL `ASan/TSan` 体检 |
| W10 | ⬜ | 单一变量优化前后实测对比、2 小时真实负载稳态、发布包与部署手册 | `v1.0`、性能报告、`windeployqt` 包、`node_agent` 部署文档、3 分钟视频 |

**时间紧时的取舍**：**W6** 是第一条可直接上 A100 服务器使用的交付线；**W7～W10** 是自研时序存储与性能优化深化线（简历区分度最高的部分）。

> **明确不做清单（防工作量膨胀红线）**
> 本主线**不做**：倍速回放（1×/4×）、时间轴拖动、复杂表格分页（历史页限制界面展示行数，全量走 CSV 导出）、24 小时挂机测试（改为 2 小时稳态）、1000 万点超大规模压测（100 万点足够拉开量化差距）、Web 前端、用户登录、Prometheus/Grafana 集成、远程杀训练任务、分布式 Raft 共识。

---

## 2. 架构、双轨分工与固定技术栈

### 2.1 运行架构与双轨分工（一套代码，Git 同步）

```mermaid
flowchart LR
    subgraph LINUX["Linux 算力节点（开发：WSL2 RTX 4050 / 部署：实验室 A100 服务器）"]
        A["apps/node_agent（纯 C++20 · 零 Qt 依赖 · 免 root）<br/>真实采集 /proc + nvidia-smi 多卡<br/>支持模拟多卡 A100 与故障注入"]
        S["apps/simulator<br/>W2 Modbus TCP 兼容测试桩"]
        B["apps/bench<br/>ext4 存储压测 · kill -9 恢复"]
        T["GCC ASan / TSan / UBSan<br/>内存与并发体检"]
    end

    subgraph WIN["Windows x64 · 个人监控上位机"]
        M["apps/monitor (Qt 6 GUI)<br/>node_agent / Modbus 双协议接入 + 曲线 + 告警<br/>+ 本地 SQLite WAL / 自研分块存储 + 历史导出"]
        P["Release · windeployqt<br/>20 Hz UI 实测与演示录屏"]
    end

    A -->|"轻量 TCP 遥测（实验室经 ssh -L 安全隧道）"| M
    S -.->|"Modbus TCP（协议兼容插件）"| M
```

- **Linux 算力节点（开发期 WSL2 / 部署期实验室 A100）**：
  - `apps/node_agent` 仅用标准 C++20 + POSIX socket + 读取 `/proc` 与 `nvidia-smi`，**不依赖 Qt、不要求 root、不要求 Docker**，编译出几百 KB 单二进制即可直接上服务器。
  - `apps/bench` 在原生 `ext4` 上执行 SQLite vs 自研分块存储压测与 `kill -9` 进程强杀恢复（仓库与压测数据放 WSL 内部目录 `~/IndustrialMonitor`，**不要在 `/mnt/d` 上跑存储压测**）。
  - `apps/simulator` 保留 W2 的 Modbus TCP 服务端，用于回归验证双协议兼容。
- **Windows x64 上位机**：负责日常主编码、`apps/monitor` 全流程监控（支持 `node_agent` 遥测与 Modbus TCP 双协议）、真实 20 Hz UI 帧率实测、`Release` + `windeployqt` 打包与演示录屏。
- **存储引擎定位**：`src/storage/` 是纯 C++20 脱离界面的独立库——监控运行时直接在 Windows `monitor` 内本地落盘；压测和崩溃恢复时同一份代码编进双端 `bench` 直接复用。

### 2.2 固定技术栈（对齐本机与 A100 部署环境）

| 轨道 / 目标 | 实际工具链与路径 | 关键约束 |
|---|---|---|
| **Windows 主环境** | Windows 11 x64、MSVC 2022 Build Tools、VS Code（`CMake Tools` / `C++ Pack` / `WSL`）、CMake 4.x、Ninja 1.13、Qt 6.8.3（`D:\Qt\6.8.3\msvc2022_64`） | 严禁混用旧版 `C:\mingw64`（GCC 8.1），构建必须在 `vcvars64.bat` 环境下走 Ninja + MSVC |
| **WSL2 开发环境** | Ubuntu 22.04 LTS（`D:\WSL\Ubuntu2204`）、GCC 11.4、CMake 3.22、Ninja 1.10、GDB 12.1、SQLite3、Qt 6.2.4、`/usr/lib/wsl/lib/nvidia-smi`、WSLg | 仅用 Qt 6.2+ 通用 API 与 `cmake_minimum_required(VERSION 3.22)`，双端零改动同编 |
| **A100 部署目标** | 任意 Linux + GCC/Clang（支持 C++20）+ `nvidia-smi` 服务器 | `apps/node_agent` **零 Qt 依赖、免 root、无需外网**，通过 `ssh -L` 隧道连接 |
| **核心语言与界面** | C++20、RAII、Qt 6 Widgets、自定义 `QPainter` | `src/core`、`src/alarms`、`src/storage`、`apps/node_agent` 均不依赖 `Qt6::Widgets` |
| **持久化与验证** | Qt SQL (`QSQLITE` + WAL) + 自研二进制分块文件、Qt Test、CTest、WSL ASan/TSan、`windeployqt` | 统一 `SampleStore` 边界，报警与配置固定存 SQLite |

### 2.3 数据流与线程边界

```mermaid
flowchart TD
    S["node_agent（A100 / WSL）或 Modbus 设备"] -->|"TCP 遥测 / Modbus TCP"| A["采集线程 · 轮询与解码"]
    A --> B["最新值与近期样本缓存"]
    B --> C["主线程 · 仪表与曲线"]
    A --> D["告警状态机（过热 / OOM / 卡死）"]
    A --> E["有界样本队列"]
    D --> F["事件记录队列"]
    E --> G["存储线程 · 批量提交"]
    F --> G
    G --> H["SQLite 或分块文件"]
    H --> I["查询线程 · 时间范围查询"]
    I --> C
```

| 模块 | 职责 | 明确边界 |
|---|---|---|
| **采集线程** | 轮询、解码、超时、指数退避重连、更新缓存、逐点检查告警 | 单事件循环管多节点/多卡，线程启动后再创建定时器与网络对象 |
| **主线程（UI）** | 每 50 ms 读一次最新快照，绘制最近 60 秒曲线 | 只在主线程操作控件，不逐点发刷新事件 |
| **存储线程** | 独立消费批次、记录写入计数与异常 | SQLite 连接在工作线程内创建与关闭，跨线程传值/不可变批次 |
| **查询线程** | 异步执行时间范围查询与 CSV 导出 | 独立只读连接或已发布索引快照，旧结果不得覆盖新筛选 |

---

## 3. 统一遥测点表、数据模型与精简目录

### 3.1 统一指标体系（同一套模型兼容 GPU 算力节点与 Modbus 设备）

**主场景 · GPU / Linux 算力节点（`apps/node_agent`，默认 1 Hz / 500 ms 可配）**

| 类别 | 点位示例 | 含义 | 来源 / 单位 |
|---|---|---|---|
| GPU（每卡独立） | `gpu0.temp` | GPU 核心温度 | `nvidia-smi` / `℃` |
| GPU（每卡独立） | `gpu0.util` | GPU 算力利用率 | `nvidia-smi` / `%` |
| GPU（每卡独立） | `gpu0.vram_used_gb` | 已用显存（可同时带总量算占比） | `nvidia-smi` / `GB` |
| GPU（每卡独立） | `gpu0.power_w` | 实时功耗 | `nvidia-smi` / `W` |
| 主机（每节点） | `host.cpu_util` | CPU 总利用率 | `/proc/stat` / `%` |
| 主机（每节点） | `host.mem_used_gb` | 已用内存 | `/proc/meminfo` / `GB` |
| 主机（每节点） | `host.load_1m` | 1 分钟平均负载 | `/proc/loadavg` |

**兼容协议 · 工业 Modbus TCP（W2 已完成，功能码 03，零基偏移）**

| 偏移 | 代号 | 含义 | 解码方式 | 示例 |
|---|---|---|---|---|
| 0 | `temp` | 温度 | 有符号 16 位整数 × 0.1 ℃ | `356 → 35.6 ℃` |
| 1 | `rpm` | 转速 | 无符号 16 位整数，rpm | `1450 → 1450 rpm` |
| 2 | `current` | 电流 | 无符号 16 位整数 × 0.01 A | `325 → 3.25 A` |
| 3 | `vibration` | 振动速度 | 无符号 16 位整数 × 0.01 mm/s | `120 → 1.20 mm/s` |

每个响应共享一次接收端 UTC 毫秒时间，超时与持续时长另用单调时钟计算。

### 3.2 最小数据模型

| 对象 | 核心字段 | 关键规则 |
|---|---|---|
| `DeviceConfig` | `device_id`、`name`、`protocol`、`host`、`port`、`unit_id`、`poll_ms` | ID 唯一、地址与周期合法 |
| `PointConfig` | `point_id`、`device_id`、`offset`、`type`、`scale`、`unit` | `point_id` 全局唯一且稳定 |
| `Sample` | `point_id`、`ts_ms`、`seq`、`value`、`quality` | 持久化加 `run_id`，身份由 `(run_id, seq)` 唯一确定 |
| `AlarmEvent` | `event_id`、`point_id`、`rule_id`、`start_ms`、`end_ms`、`peak`、`ack_ms`、`reason` | 确认与恢复分离，未恢复时 `end_ms` 为空 |
| `ConnectionEvent` | `device_id`、`ts_ms`、`state`、`reason` | 记录掉线与重连，解释历史缺口 |

统一范围查询为左闭右开 **`[start_ms, end_ms)`**，按时间、`run_id`、`seq` 排序。超时不写零值，实时界面保留最后有效值并标“已过期”；历史曲线跳过无效值并在离线区间断开。

### 3.3 精简目录与 `SampleStore` 边界

| 路径 | 职责 |
|---|---|
| `apps/node_agent/` | **纯 C++20、零 Qt 依赖、免 root** 的 Linux 遥测代理（`/proc` + `nvidia-smi` + 模拟多卡与故障注入） |
| `apps/simulator/` | W2 保留的 Modbus TCP 模拟器（兼容测试桩） |
| `apps/monitor/` | Qt Widgets 上位机（设备/GPU 列表、实时曲线、告警页、历史查询/导出） |
| `apps/bench/` | 固定样本生成、回放、双存储统计与一致性核对 |
| `src/core/` | 配置、点表、解码、样本与时钟接口（无 Widgets 依赖） |
| `src/acquisition/` | 多协议采集会话（`node_agent` TCP / Modbus TCP）、调度与指数退避重连 |
| `src/alarms/` | 四态滞回告警规则引擎与事件生成（无 Widgets 依赖） |
| `src/storage/` | `SampleStore` 接口、SQLite WAL 实现、自研分块文件实现（无 Widgets 依赖） |
| `tests/` | 单元测试、回环通信、存储一致性与崩溃恢复测试 |
| `configs/`、`docs/`、`scripts/` | 示例配置、协议与格式规范、部署手册、性能报告、启动与打包脚本 |

以 `SampleStore` 为边界，只定义 5 个方法：`open`、`appendBatch`、`flush`、`queryRange`、`close`。报警与配置固定保留在 SQLite；样本存储通过启动配置切换（SQLite WAL 或自研分块文件），暂缓在线热切换。

---

## 4. 分周精简任务清单（W1～W10）

### 阶段一 · W1～W2 · 双端骨架与协议基础（已完成）

**W1｜跨平台工程与核心解码**
- [x] 建立 Git 仓库与顶层 `CMakeLists.txt`（`CMAKE_CXX_STANDARD 20`），包含 `monitor`、`simulator`、`core_tests` 三个目标。
- [x] 完成点表与 JSON 示例配置，编写内存假数据单测，覆盖负温度（有符号转换）、比例换算、非法配置与短响应。
- [x] 最小主窗口用定时器展示假数据（编号、温度、转速、更新时间），界面与数据源解耦。
- [x] 在 Windows（MSVC + Ninja）与 WSL（GCC + Ninja）双端完成干净构建与 `ctest`，记录编译命令到 README。

**W2｜双进程 Modbus TCP 与跨系统联调**
- [x] `simulator` 基于 `QModbusTcpServer` 维护连续寄存器，支持固定种子波动与手动升温/断端口参数。
- [x] `monitor` 基于 `QModbusTcpClient` 发起异步轮询（单设备同刻最多 1 个在途请求），正确处理超时、异常回复与对象清理。
- [x] 用原始值 `356 / 1450 / 325 / 120` 及负温度核对解码结果，分别验证 Windows 单机与 **WSL 跑 `simulator` ↔ Windows 跑 `monitor`** 跨端通信，打标签 `v0.1`。

### 阶段二 · W3～W4 · 真实 GPU/Linux 遥测、多节点隔离与可视化

**W3｜零依赖 `node_agent`、独立采集线程与退避重连**
- [ ] 新增 **纯 C++20、零 Qt 依赖** 的 `apps/node_agent`：在 Linux 实测采集 `/proc/stat`、`/proc/meminfo`、`/proc/loadavg` 与 `nvidia-smi` 多卡指标（本机 WSL RTX 4050 可直接跑通），通过轻量行协议 / JSON TCP 暴露只读指标，并支持 `--simulate-gpus N` 与手动故障注入（过热/显存打满/利用率为零/断端口）。
- [ ] 将采集层移入独立工作线程，单事件循环同时管理多节点/多卡（含 `node_agent` 与兼容 Modbus 会话）；实现连接中 / 在线 / 等待重连 / 已停止四态，连续 3 次超时按 `1 / 2 / 4 / 8 s` 指数退避重连。
- [ ] 断开单个节点/端口 30 秒，验证其余节点不受影响且恢复后 10 秒内重新出数；在 WSL 开启 `ASan/UBSan` 与 `TSan` 跑采集与队列并发体检。

**W4｜实时曲线与节流统计**
- [ ] 完成节点/GPU 列表、实时读数、连接状态、过期标记与 60 秒滚动缓存（满则覆盖旧值，告警仍逐点检查）。
- [ ] 自定义 `QPainter` 曲线按 20 Hz 节流重绘，高频数据按像素列保留最小值与最大值；分开显示采集频率、刷新频率与写队列深度。
- [ ] 在 Windows 下连续运行 30 分钟（期间跑真实 GPU 负载/模拟多卡、缩放窗口、切换设备），确认暂停绘图不影响采集计数，打标签 `v0.2`。

### 阶段三 · W5～W6 · 持久化、LLM 训练告警与 A100 首版交付

**W5｜SQLite WAL 基线与有界背压**
- [ ] 定义 `runs / devices / points / samples / alarms / connection_events` 表，`(run_id, seq)` 唯一约束防重，建 `(point_id, ts_ms)` 索引。
- [ ] 工作线程开启 WAL 模式，预编译语句 + 事务批量提交（满 500 点或等待 200 ms 触发）；有界写队列上限 50,000 点，80% 警告、满时拒收并累计提示。
- [ ] 实现优雅停机排空（先停采集 → 排空提交 → 关连接 → 退线程）；用确定性 10 万点验证重启总数、边界与重复批次去重。

**W6｜LLM 训练告警状态机、回溯与 `v0.3` 交付**
- [ ] 实现正常 / 等待触发 / 报警中 / 等待恢复四态，支持面向真实 LLM 训练的三类核心规则：
  - **GPU 过热**：温度连续 ≥ 80 ℃ 满 3 秒触发，≤ 75 ℃ 满 5 秒恢复；
  - **显存 OOM 预警**：显存占比连续 ≥ 92% 满 3 秒触发，≤ 85% 满 5 秒恢复；
  - **训练卡死/空转**：显存 ≥ 80% 且 GPU 利用率连续 = 0% 满 10 秒触发。
- [ ] 离线清除待计时并标“数据中断”，确认仅记 `ack_ms`；用可控时钟单测覆盖短尖峰、阈值抖动、确认与断线。点击报警异步回溯前后各 30 秒历史曲线。
- [ ] 完成最小历史页（按节点/指标/时间查询，表格限显行数，全量走原始 CSV 导出，切换条件作废旧查询）；编写 `docs/a100_deploy.md` 免 root 部署与 `ssh -L` 隧道指南，打标签 `v0.3`。

> **W6 决策点**：实验室 A100 服务器到位后，直接编译上传 `node_agent` 即可开始真机长期采集；无未解释缺失/卡死即进入存储引擎深化线。

### 阶段四 · W7～W9 · 自研轻量时序存储引擎

**W7｜`bench` 工具与 SQLite 基线**
- [ ] 新建 `apps/bench`，直接调用 `SampleStore`；固定随机种子生成 **100 万点** 测试集，并编写内存参考实现校验 `[start_ms, end_ms)` 排序、空结果、重复时间戳。
- [ ] 分别在 **Windows** 与 **WSL 原生 `ext4`** 下运行 SQLite 写入、重启、单/多测点范围查询自动化测试，保存基线 CSV 与环境信息。

**W8｜自研二进制分块文件**
- [ ] 实现单写者追加分块文件：按测点分块、按批次封装，块大小可配（如 256 / 1024 点，`flush` 允许短块）。
- [ ] 定义文件头（版本、字节序）、块头（`point_id`、起止时间、记录数、长度、CRC32）、数据区（`run_id`、`seq`、`ts_ms`、`value`、`quality`）与批次提交标记；**逐字段固定宽度编码**，禁止直接 `memcpy` 结构体。
- [ ] 顺序读回全部已提交批次并与内存参考逐条核对（覆盖空文件、单点、跨块、同毫秒多值、未写完尾块）。

**W9｜索引查询、崩溃恢复与双端体检**
- [ ] 维护按测点的块目录（时间范围、偏移、长度）；有序不重叠时二分定位，重叠/乱序时扫相交块后统一排序；仅发布完整提交批次的只读索引快照。
- [ ] 模拟批次头/数据区/提交标记三处异常截断，并在 **WSL 下用 `kill -9` 强杀写入进程**验证重启扫描重建目录、隔离未确认尾块、绝不静默丢弃已提交数据。
- [ ] 配置切换 SQLite 与分块文件跑 100 组固定查询核对一致性；WSL 开 `ASan/TSan/UBSan` 复测 `core_tests` 与 `storage_tests`，打标签 `v0.4`。

> **恢复边界声明**：基础版验证进程异常退出后已提交批次可读；普通缓冲刷新不等于掉电安全，不同实现的持久性设置必须在报告中分开写明。

### 阶段五 · W10 · 对比优化与打包发布

**W10｜一次有证据的优化与 `v1.0` 发布**
- [ ] 按第 5 节执行基准矩阵，只改一个主要因素（如批大小、块大小或索引策略），保留优化前后提交号与原始数据并复测解释收益与代价（若 SQLite 某项更快，如实分析原因）。
- [ ] 完成 1 次 **2 小时** 常规负载稳态运行（优先使用真实 GPU 负载或模拟多卡 A100，每分钟记录内存与队列深度）。
- [ ] 构建 Windows `Release` 并用 `windeployqt` 打包验收；整理 README、格式规范、实验报告、A100 部署指南与 **3 分钟演示视频**，打标签 `v1.0`。

---

## 5. 精简验收与性能实验

### 5.1 核心验收矩阵（5 个高回报场景）

| 场景 | 输入与环境 | 观察指标与目标 |
|---|---|---|
| 真实遥测与故障隔离 | WSL 真实 `/proc` + GPU（+ 模拟 3 卡）+ 1 个 Modbus 节点，30 分钟 | 单节点断开不影响其余节点，恢复 10 秒内重新出数 |
| 常规稳定性 | 同上（或 A100 实机），**2 小时** | 内存无持续上涨，写队列无长期积压 |
| 多节点/多卡扩展 | 模拟 16 / 64 张 GPU 节点并发接入 | 验证单事件循环扩展性与故障隔离能力 |
| 存储基准对比 | `bench` 100 万点（Windows + WSL `ext4`） | 写入吞吐、提交延迟 P95、单/多测点查询 P50/P95、每点字节数 |
| 异常与崩溃恢复 | 断线、队列满背压、截断尾块 / WSL `kill -9` | 错误可见可计数；已提交批次 100% 可追溯、无重复计数 |

### 5.2 一致性等式与实验记录表

- **数据不丢不重**：`成功解码唯一采样数 = 已提交 + 待提交（队列与在途）+ 明确拒收/终止失败数`（停机后待提交应归零）。
- **实验公平性**：同一台机器、同一 Release 构建、相同输入序列，预热后至少 3 轮，每类查询 ≥ 100 次；磁盘占用须计入 WAL / 索引 / 辅助文件。

| 指标 | SQLite WAL 批量事务 | 分块文件 | 优化后分块文件 |
|---|---|---|---|
| 运行平台 / 持久性 / 批大小 | 待填 | 待填 | 待填 |
| 已提交吞吐（点/秒） | 待测 | 待测 | 待测 |
| 采集至提交延迟 P95（ms） | 待测 | 待测 | 待测 |
| 单测点短窗查询 P95（ms） | 待测 | 待测 | 待测 |
| 多测点范围读取 P95（ms） | 待测 | 待测 | 待测 |
| 每点磁盘占用（字节） | 待测 | 待测 | 待测 |
| 峰值常驻内存（MiB） | 待测 | 待测 | 待测 |
| 恢复耗时 / 缺失记录数 | 待测 | 待测 | 待测 |

---

## 6. 演示脚本、简历亮点与可选拓展

### 6.1 3 分钟最终演示脚本

| 时间 | 画面与操作 | 证明的能力 |
|---|---|---|
| 0:00～0:30 | 在 WSL / A100 启动零依赖 `node_agent`，Windows 监控端接入显示真实 GPU 与主机曲线 | 免 root 跨系统真实遥测（零玩具感） |
| 0:30～1:00 | 跑真实 GPU 负载或触发模拟过热/显存 OOM/卡死告警，并手动确认 | 实用告警规则、持续时间防抖、确认分离 |
| 1:00～1:30 | 断开单节点/模拟多卡中的一张，观察其余节点继续刷新再恢复 | 故障隔离、过期标记、退避自动重连 |
| 1:30～2:00 | 告警恢复后点击事件回看前后 30 秒历史曲线并导出 CSV | 滞回恢复、异步历史回溯、数据核对 |
| 2:00～2:30 | 展示同一份监控/存储代码兼容 W2 Modbus TCP 设备接入 | 协议抽象与扩展能力 |
| 2:30～3:00 | 展示 SQLite vs 分块文件 100 万点实测表与 `kill -9` 恢复结果 | 自研时序存储、性能量化与局限分析 |

### 6.2 简历亮点映射（每项都有代码、真机运行与测试支撑）

1. **免 root 跨平台 GPU/Linux 遥测与多协议采集架构**：用纯 C++20 编写零 Qt 依赖的 `node_agent`（可直接部署至实验室 A100 服务器），真实采集 Linux `/proc` 与 `nvidia-smi` 多卡指标，并统一兼容工业 Modbus TCP 协议；单事件循环管理多节点并发、指数退避重连与单点故障隔离，经 WSL `ASan/TSan/UBSan` 体检。
2. **多线程解耦、有界背压与实时可视化**：采集/存储/查询/UI 四线程职责分离，50,000 点有界写队列实现 80% 警告与满队列拒收背压；自定义 `QPainter` 曲线实现 20 Hz 节流刷新与像素列 min/max 极值保留降采样，防止尖峰丢失与界面卡顿。
3. **面向 LLM 训练的四态滞回告警引擎**：基于单调时钟实现持续触发、滞回恢复与确认/恢复分离，支持 GPU 过热、显存 OOM 预警、高显存低利用率卡死检测及告警前后 30 秒异步回溯。
4. **自研二进制分块时序存储与量化对照**：定义固定宽度编码、CRC32 校验与批次提交标记，实现块目录二分检索、只读索引快照与 `kill -9`/尾块截断崩溃恢复；基于 100 万点基准与 SQLite WAL 完成吞吐、P95 延迟、空间占用对比与单变量优化复测。

### 6.3 可选拓展（W10 之后按兴趣选做）

- **更低采集开销**：在 `node_agent` 中通过 `dlopen("libnvidia-ml.so")` 直接调用 NVML C API，替代周期性启动 `nvidia-smi` 子进程，并量化对比 CPU 开销。
- **更高压缩比**：为分块时间戳增加差值编码（Delta Encoding）与浮点定标，对比磁盘占用、解码耗时与查询延迟。
- **服务端持久化**：将 `src/alarms` + `src/storage` 集成进 Linux 端独立守护进程，支持关闭笔记本后服务器侧仍持续 7×24 记录训练曲线。

---

## 7. 开发时查阅的官方资料

| 使用时机 | 官方资料 |
|---|---|
| W2 理解请求与回复 | [Qt Modbus Client](https://doc.qt.io/qt-6/qtserialbus-modbus-client-example.html) |
| W2 编写设备模拟器 | [Qt Modbus Server](https://doc.qt.io/qt-6/qtserialbus-modbus-server-example.html) |
| W3 采集 Linux 主机指标 | [Linux proc(5) manual](https://man7.org/linux/man-pages/man5/proc.5.html) |
| W3 采集 NVIDIA GPU 指标 | [NVIDIA NVML / nvidia-smi Reference](https://docs.nvidia.com/deploy/nvidia-smi/index.html) |
| W3 拆分采集与界面 | [Threads and QObjects](https://doc.qt.io/qt-6/threads-qobject.html) |
| W5 管理读写连接 | [QSqlDatabase](https://doc.qt.io/qt-6/qsqldatabase.html) |
| W5、W7 检查持久化配置 | [SQLite Write-Ahead Logging](https://sqlite.org/wal.html) |
| W10 制作 Windows 发布包 | [Qt for Windows Deployment](https://doc.qt.io/qt-6/windows-deployment.html) |
