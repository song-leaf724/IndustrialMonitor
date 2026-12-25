# W3～W4 验收记录

实测环境为 Windows 11、MSVC 2022、Qt 6.8.3，以及 WSL2 Ubuntu 22.04、GCC 11.4、Qt 6.2.4。真实 GPU 为 NVIDIA GeForce RTX 4050 Laptop GPU。未在 A100 服务器上验收。

## 自动化测试

| 目标 | 验证内容 |
|---|---|
| `core_tests` | 寄存器类型、缩放、短响应、点表与配置校验 |
| `modbus_tests` | 正负温度、断线、手动重连 |
| `telemetry_tests` | 拆分响应、单请求轮询、非数值字段、超时、64 KiB 上限与主动停止 |
| `monitor_tests` | 多节点隔离、单个指标失效、历史断点、连续 3 次超时、自动重连、手动停启、极值保留和暂停绘图 |
| `node_agent_loopback` | Linux 独立代理，使用可控的 `nvidia-smi` 替身验证稀疏卡号、缺失字段、多连接、半关闭、故障注入与子进程超时恢复 |

Windows Debug 和 Release 各 4 组测试全部通过。WSL Debug 的 5 组测试连续两轮通过。单独构建 Linux 代理后，回环测试也通过。常规 CTest 跳过需要真实代理的 `liveDashboard`，该用例单独运行。

## 跨系统联调与长测

Windows 在隐藏的原生 Qt 窗口内运行 [liveDashboard](../tests/monitor_tests.cpp)，连接 WSL2 上独立编译的 Release 代理。主机与 GPU 每秒轮询一次。Modbus 回环服务端每 200 ms 接收一次轮询。

- 同时接入真实主机、RTX 4050、3 张模拟卡和 1 个电机回环节点。
- 第 4 秒断开电机，第 34 秒重开监听，第 44 秒确认读数恢复有效。每 10 秒检查 GPU 节点的采集批次仍在增长。
- 第 10～15 秒暂停绘图。运行中每 10 秒更改窗口大小、轮换所选节点，并切换 GPU 分组。自动化测试另行断言暂停时图表帧计数保持不变、采集计数继续增长。
- 测试使用单调时钟计算滚动窗口和持续时间，界面时间戳来自接收端系统时钟。曲线每 50 ms 请求刷新，帧数只统计实际绘制的数据帧。

Windows Release 另行完成 90 秒复测。第 44 秒电机读数已恢复，第 90 秒记录到代理 91 批、电机 300 批，曲线实际绘制 1704 帧。此次数包含暂停绘图的 5 秒。

Windows Debug 完成两次独立的 30 分钟联调。并发调整后的复测记录见[每分钟累计计数](w4_soak.csv)。每次测试都包含一次 30 秒断线和一次 5 秒暂停。表中平均帧率按实际绘制帧数除以 1800 秒计算，包含暂停时间。

| 30 分钟联调 | 代理采集批次 | 电机采集批次 | 曲线帧数 | 平均帧率 |
|---|---:|---:|---:|---:|
| 首轮完整运行 | 1,799 | 8,851 | 35,732 | 19.85 帧/秒 |
| 并发调整后复测 | 1,799 | 8,848 | 35,659 | 19.81 帧/秒 |

复测后又将控件长期保存的字符串改为独立副本。该改动通过 Windows Release 90 秒联调和 WSL 测试。以上计数来自接收端，不代表 GPU 硬件采样率或写盘吞吐。

### 复现步骤

先在 WSL2 仓库根目录启动代理。

```bash
cmake -S apps/node_agent -B build-agent-w34 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-agent-w34
ctest --test-dir build-agent-w34 --output-on-failure
./build-agent-w34/node_agent --simulate-gpus 3 --port 19091
```

另开 Windows PowerShell，从仓库根目录运行。Qt Test 的默认单用例时限不足 30 分钟，需增加进程级时限。测试会在第 59 秒保存[仪表盘截图](w4_dashboard.png)。

```powershell
$env:Path = "D:\Qt\6.8.3\msvc2022_64\bin;" + $env:Path
$env:QT_QPA_PLATFORM = "windows"
$env:QTEST_FUNCTION_TIMEOUT = "1950000"
$env:MONITOR_SOAK_SECONDS = "1800"
$env:MONITOR_AGENT_PORT = "19091"
$env:MONITOR_SCREENSHOT = "dashboard.png"
Set-Location build-win-debug
.\tests\monitor_tests.exe liveDashboard -o soak-final.log,txt
Get-Content soak-final.log
```

## WSL 内存及线程检查

以下命令在仓库根目录运行。ASan 与 UBSan 使用同一个构建目录，TSan 单独构建。运行测试时先退出同端口的测试实例。

```bash
cmake --preset linux-gcc-asan
cmake --build --preset linux-gcc-asan -j4
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --preset linux-gcc-asan --repeat until-fail:2 --output-on-failure

cmake --preset linux-gcc-tsan
cmake --build --preset linux-gcc-tsan -j4
QT_QPA_PLATFORM=offscreen setarch x86_64 -R ./build-linux-tsan/apps/monitor/monitor \
  --config configs/demo_mixed.json --log-stdout --auto-quit-ms 6000
QT_QPA_PLATFORM=offscreen setarch x86_64 -R ./build-linux-tsan/tests/monitor_tests
TSAN_OPTIONS=ignore_noninstrumented_modules=1:halt_on_error=1 \
  setarch x86_64 -R ctest --preset linux-gcc-tsan --output-on-failure
```

- ASan + UBSan 共 5 组连续两轮通过。沿用 [W2 记录](w2_modbus_log.md) 的 `detect_leaks=0`，这次不作泄漏检测结论。
- 本机 TSan 默认启动曾报告 `unexpected memory mapping`。预设使用 `-no-pie`，复测用 `setarch x86_64 -R` 仅调整该测试进程及其子进程的地址随机化。
- 直接启动已插桩的监控程序未报告竞态。未过滤的 `monitor_tests` 连续四次复测 在系统 `libQt6Test.so.6+0x2c7ab` 仍报告一次 `double lock of a mutex`。仅检查已插桩模块时，5 组通过。此结果不覆盖未插桩的 Qt 库内部行为。
