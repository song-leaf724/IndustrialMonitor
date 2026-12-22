# W2 Modbus TCP 通信与断线验证日志

本文记录 W2 里程碑（`v0.1`）在 **Windows 11（MSVC 2022 + Qt 6.8.3）** 与 **WSL2 Ubuntu 22.04（GCC 11.4 + Qt 6.2.4）** 下的实测通信输出。

## 1. Windows 双进程联调（正向值 `356, 1450, 325, 120` + 对端断开）

模拟器启动参数：

```bat
simulator.exe --mode fixed --raw 356,1450,325,120 --auto-quit-ms 5000
```

```text
[SIM] state=STOPPED mode=fixed raw=[356, 1450, 325, 120] (35.6 C, 1450 rpm, 3.25 A, 1.2 mm/s)
[SIM] Listening Modbus TCP on 127.0.0.1:15020 (unit=1)
[SIM] state=LISTENING mode=fixed raw=[356, 1450, 325, 120] (35.6 C, 1450 rpm, 3.25 A, 1.2 mm/s)
[SIM] Stopped listening on 127.0.0.1:15020
```

监控端输出（`monitor.exe --log-stdout --auto-quit-ms 6000`）：

```text
[14:33:26.869Z][M01] Connecting to 127.0.0.1:15020 (unit=1, regs=0..3, poll=200 ms)
[STATUS] 连接中 — 正在连接 127.0.0.1:15020
[14:33:26.950Z][M01] Connected to 127.0.0.1:15020
[STATUS] 在线 (Modbus TCP) — 已连接 127.0.0.1:15020
[14:33:27.032Z][M01] Poll #1 OK: M01.temp=35.60, M01.rpm=1450.00, M01.current=3.25, M01.vibration=1.20
[14:33:29.913Z][M01] Modbus device error (3): TCP socket error (The remote host closed the connection).
[STATUS] 通信错误 — TCP socket error (The remote host closed the connection).
[14:33:29.924Z][M01] Disconnected: TCP socket error (The remote host closed the connection).
[STATUS] 离线 — TCP socket error (The remote host closed the connection).
```

## 2. 跨系统联调：WSL2 `simulator` ↔ Windows `monitor`（负温度 `-50 → -5.0 ℃` + 断线）

WSL2 模拟器输出：

```text
[SIM] state=STOPPED mode=fixed raw=[-50, 1450, 325, 120] (-5 C, 1450 rpm, 3.25 A, 1.2 mm/s)
[SIM] Listening Modbus TCP on 0.0.0.0:15020 (unit=1)
[SIM] state=LISTENING mode=fixed raw=[-50, 1450, 325, 120] (-5 C, 1450 rpm, 3.25 A, 1.2 mm/s)
[SIM] Stopped listening on 0.0.0.0:15020
```

Windows 监控端输出（`monitor.exe --host 127.0.0.1 --port 15020 --log-stdout --auto-quit-ms 5000`）：

```text
[14:35:31.861Z][M01] Connecting to 127.0.0.1:15020 (unit=1, regs=0..3, poll=200 ms)
[STATUS] 连接中 — 正在连接 127.0.0.1:15020
[14:35:31.912Z][M01] Connected to 127.0.0.1:15020
[STATUS] 在线 (Modbus TCP) — 已连接 127.0.0.1:15020
[14:35:31.933Z][M01] Poll #1 OK: M01.temp=-5.00, M01.rpm=1450.00, M01.current=3.25, M01.vibration=1.20
[14:35:33.569Z][M01] Modbus device error (3): TCP socket error (The remote host closed the connection).
[STATUS] 通信错误 — TCP socket error (The remote host closed the connection).
[14:35:33.575Z][M01] Disconnected: TCP socket error (The remote host closed the connection).
[STATUS] 离线 — TCP socket error (The remote host closed the connection).
```

## 3. WSL2 ASan/UBSan 说明

- `core_tests` 在 ASan + UBSan + LSan 下 **0 错误、0 泄漏通过**。
- `modbus_tests` 所有 4 个用例在 ASan + UBSan 下全部 `PASS`（`ASAN_OPTIONS=detect_leaks=0 ctest --preset linux-gcc-asan` 100% 通过）；启用 LSan 时会在系统库 `libQt6SerialBus.so.6+0x38e6b` 报告 108 字节（2×48B + 2×30B）内部残留，与项目业务代码无关。
