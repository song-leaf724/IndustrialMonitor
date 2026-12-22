# IndustrialMonitor

工业设备数据采集、实时监控与时序存储系统（C++20 / Qt 6 / Windows + WSL2 双轨）。

详细路线见 [工业设备监控系统_12周开发计划.md](工业设备监控系统_12周开发计划.md)。

## 当前进度：W1

- `industrial_core`：JSON 点表配置加载/校验、Modbus 保持寄存器解码（仅依赖 `Qt6::Core`）。
- `monitor`：最小监控主窗口，通过 `MotorDataSource` 抽象与 `MockDataSource` 解耦，展示电机编号/名称、温度、转速、电流、振动速度、质量与更新时间。
- `simulator`：W1 骨架程序，校验配置加载与 `QModbusTcpServer` 运行库可用（W2 开启真实 Modbus TCP 服务）。
- `core_tests`：覆盖正负温度换算、短响应拒绝、配置校验、`QSQLITE` 与 `Qt6::SerialBus` 运行时检查。

## 固定开发环境

| 轨道 | 工具链 |
|---|---|
| Windows x64 | MSVC 2022 Build Tools (`19.44`)、CMake `4.5.2`、Ninja `1.13.2`、Qt `6.8.3` (`D:\Qt\6.8.3\msvc2022_64`) |
| WSL2 (Ubuntu 22.04) | GCC `11.4.0`、CMake `3.22.1`、Ninja `1.10.1`、GDB `12.1`、Qt `6.2.4`、WSLg |

> **注意**：Windows 构建请勿混用旧版 MinGW（如 `C:\mingw64` GCC 8.1）；WSL 请克隆到 Linux 内部目录（如 `~/IndustrialMonitor`），不要直接在 `/mnt/d` 下构建或运行 SQLite/存储压测。

## Windows 构建与运行（cmd / VS 开发者命令行）

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "PATH=D:\Qt\6.8.3\msvc2022_64\bin;%PATH%"

cmake --preset win-msvc-debug
cmake --build --preset win-msvc-debug
ctest --preset win-msvc-debug --output-on-failure

build-win-debug\apps\simulator\simulator.exe
build-win-debug\apps\monitor\monitor.exe
```

## WSL2 Linux 构建、ASan 体检与运行

```bash
git clone /mnt/d/IndustrialMonitor ~/IndustrialMonitor
cd ~/IndustrialMonitor

# 常规 Debug 构建与测试
cmake --preset linux-gcc-debug
cmake --build --preset linux-gcc-debug
ctest --preset linux-gcc-debug --output-on-failure

# 运行（WSLg 自动弹窗）
./build-linux-debug/apps/simulator/simulator
./build-linux-debug/apps/monitor/monitor

# ASan + UBSan 体检
cmake --preset linux-gcc-asan
cmake --build --preset linux-gcc-asan --target core_tests
ctest --preset linux-gcc-asan --output-on-failure
```

## 常用命令行参数

- `monitor --config <path>`：指定配置文件路径（默认读取 `configs/demo_single_motor.json`）。
- `monitor --auto-quit-ms <ms>`：启动 N 毫秒后自动退出（用于冒烟验证）。
- `simulator --config <path>`：指定配置文件路径。
