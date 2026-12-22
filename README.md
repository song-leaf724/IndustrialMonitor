# IndustrialMonitor

工业设备数据采集、实时监控与时序存储系统（C++20 / Qt 6 / Windows + WSL2 双轨）。

详细路线见 [工业设备监控系统_12周开发计划.md](工业设备监控系统_12周开发计划.md)。

## 当前进度：W2 (`v0.1`)

- `industrial_core`：JSON 点表配置加载/校验、Modbus 保持寄存器解码（仅依赖 `Qt6::Core`）。
- `industrial_acquisition`：基于 `QModbusTcpClient` 的异步轮询客户端（单设备同刻最多 1 个在途请求、超时/异常处理、`QModbusReply` 安全清理、通信日志与手动重连）。
- `simulator`：基于 `QModbusTcpServer` 的独立电机模拟器，支持波动/固定/升温模式、负温度原始值、绑定地址/端口覆盖及交互式故障命令。
- `monitor`：默认连接真实 Modbus TCP（支持 `--source mock` 退回内存源），断开/超时保留最后有效值并标为 `Stale（已过期）`，内置通信日志面板与手动连接/断开按钮。
- `core_tests` & `modbus_tests`：覆盖解码、配置校验、真实回环正负温度读取、断线检测与手动重连。

## 固定开发环境

| 轨道 | 工具链 |
|---|---|
| Windows x64 | MSVC 2022 Build Tools (`19.44`)、CMake `4.5.2`、Ninja `1.13.2`、Qt `6.8.3` (`D:\Qt\6.8.3\msvc2022_64`) |
| WSL2 (Ubuntu 22.04) | GCC `11.4.0`、CMake `3.22.1`、Ninja `1.10.1`、GDB `12.1`、Qt `6.2.4`、WSLg |

> **注意**：Windows 构建请勿混用旧版 MinGW（如 `C:\mingw64` GCC 8.1）；WSL 请克隆到 Linux 内部目录（如 `~/IndustrialMonitor`），不要直接在 `/mnt/d` 下构建或运行 SQLite/存储压测。

## Windows 构建与测试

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

## WSL2 Linux 构建、ASan 体检与跨系统联调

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

## 模拟器交互命令

`heat <C>` | `normal` | `fixed <r0> <r1> <r2> <r3>` | `drop` | `resume` | `status` | `quit`

示例日志见 [docs/w2_modbus_log.md](docs/w2_modbus_log.md)。
