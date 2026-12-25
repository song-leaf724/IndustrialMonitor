# W5 验收记录

Windows 11（MSVC 2022、Qt 6.8.3）Debug 干净构建后 6 组测试通过。WSL2 Ubuntu 22.04（GCC 11.4、Qt 6.2.4）Debug 共 7 组通过，包含额外的 Linux 采集代理回环测试。构建步骤和数据库路径见 [README](../README.md)。

## 验证范围

| 用例 | 实测结果 |
|---|---|
| [SQLite 存储](../tests/sqlite_store_tests.cpp) | 200 批 × 500 点，关闭并重新打开后重放末批，新增 0 条。只读重开共 100,000 点，逐条核对设备、测点、值、质量、序号和时间。另验证左闭右开边界、跨运行同时间排序、点位归属冲突回滚和独立只读连接。 |
| [写队列](../tests/storage_writer_tests.cpp) | 用可暂停的测试存储固定 500 点在途，39,999 点排队时无警告，40,000 点触发警告。剩余 10,000 时拒绝 10,001 点，填满后再拒绝 2 点。累计拒收 10,003 点，解除阻塞后提交 50,500 点，待写清零。另覆盖 200 ms 超时、尾批排空、打开及写入失败。 |
| [监控端](../tests/monitor_tests.cpp) | 两次启动采集服务，模拟 GPU 指标缺失，验证保留的过期值不会重复写入。通过界面查询上次运行的点位，最终确认两个运行 ID，持久化总数与有效采集总数相等。 |
| Windows 独立进程 | 两次使用同一路径运行 mock，每次提交 28 条，共 56 条、2 个运行 ID、4 个点位。独立 SQLite 只读核对 WAL 模式、完整性与外键。 |
| WSL 独立进程 | 真实 RTX 4050、3 张模拟卡和主机指标共 23 个点位。两次运行各提交 69 条，共 138 条、2 个运行 ID。两次退出时待写、重复、拒收和失败数均为 0。 |

计数来自此次短时联调。实际采集批次数随进程启动和定时器调度变化，10 万点用例使用固定输入。满队列由测试替身控制写入速度，未测量磁盘极限吞吐或掉电恢复能力。

## 单独复测

在配置好 Qt 环境的仓库根目录执行。测试使用临时数据库。

```bat
ctest --preset win-msvc-debug -R "sqlite_store_tests|storage_writer_tests|monitor_tests" --output-on-failure
```

```bash
ctest --preset linux-gcc-debug -R 'sqlite_store_tests|storage_writer_tests|monitor_tests' --output-on-failure
```

[SampleStore](../src/storage/include/industrial/storage/sample_store.h) 按 `[start_ms, end_ms)` 查询。指定上限时先选最新 N 条，再按时间、运行 ID、无符号序号升序返回。历史窗口反转顺序展示。写线程的每次提交均为完整事务，正常退出后可用 `--log-stdout` 核对 `pending=0`。
