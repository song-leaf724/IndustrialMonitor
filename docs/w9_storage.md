# W9 · 分块索引、双存储与进程异常恢复

本文记录 v0.4 的行为。自 [v1.0](w10/README.md) 起，相邻块共享边界时间戳时仍可使用二分查找，文件格式保持不变。

## 选择样本存储

监控端和 `bench` 都接受 `--storage sqlite` 或 `--storage chunk`，默认使用 SQLite。启动后不能热切换，`--no-storage` 与显式指定存储后端互斥。

| 启动参数 | 样本写入、查询、回溯及原始 CSV 来源 | 告警 |
|---|---|---|
| `--db demo.db` | `demo.db` 的 samples 表 | `demo.db` 的 alarms 表 |
| `--db demo.db --storage chunk` | `demo.db.imc` | `demo.db` 的 alarms 表 |
| `--no-storage` | 仅实时内存数据 | 仅本次运行 |

切换后端不会迁移或合并旧样本。同一个 `--db` 会复用告警记录，查看旧告警的曲线时应选择当时写入样本的后端。省略 `--db` 时沿用原来的应用数据目录。「历史记录」按钮的悬浮提示显示当前样本路径。

在仓库根目录按 [README](../README.md#快速运行) 构建，将预设名中的 `debug` 换为 `release`。以下示例使用模拟电机。

```bat
build-win-release\apps\monitor\monitor.exe --source mock --storage chunk --db build-win-release\demo.db --log-stdout
```

```bash
./build-linux-release/apps/monitor/monitor --source mock --storage chunk --db build-linux-release/demo.db --log-stdout
```

## 查询如何定位到块

每次独立打开 IMC1 文件时，[存储实现](../src/storage/src/chunk_store.cpp) 从文件头顺序校验已提交批次，恢复去重集合并重建内存目录。[W8 字节布局](w8_chunk_format.md#字节布局) 保持不变，无需单独维护索引文件。

- [块目录](../src/storage/src/chunk_directory.cpp) 按测点记录设备、块偏移、长度、时间上下界和校验值。同批内的块共享运行 ID 字典。
- 时间区间严格递增且不相交时，二分查找第一个 `maxTs >= start_ms` 的块，遇到 `minTs >= end_ms` 即停止。某个测点出现重叠、相同边界或乱序后，遍历该测点的目录项，只读取相交的块。
- 命中的块再次校验 CRC32，按左闭右开区间过滤记录，按时间、运行 ID、无符号序号排序。表格查询用小顶堆保留最新 N 条。CSV 使用同一个快照，按块起始时间划分互不重叠的窗口，避免拆开同一时间戳。高度重叠的数据可能使单个窗口较大。
- 监控端让写线程与查询任务共享 `ChunkSnapshots`。写入成功并刷新后才发布完整批次。已有读者仍持有旧目录时，写入端复制目录再追加。各读者各自打开文件，查询期间不持有发布锁。重开读者才能看到后续批次。

独立冷启动的扫描时间仍随文件大小增长。写入端维护的去重集合也随样本数增长。索引优化的对象是打开之后的范围查询。

## 恢复规则

1. 只读打开只访问完整批次，保留原文件。
2. 持有独占写锁的写入端遇到不足 24 字节的批次头，或校验通过的批次头声明长度超过文件剩余字节时，会把残尾保存到同目录的 `原文件名.tail-UUID`。备份写入、刷新并读回比对成功后，才把主文件截到最后一个完整批次。日志显示隔离路径。
3. 文件头错误、完整批次校验失败、重复身份或测点归属冲突都会阻止打开。此时应保留原件排查，程序不会自动跳过损坏批次。
4. 重试时以 `(run_id, seq)` 去重。再次提交已确认记录不会重复计数。只有上游仍保留未提交的样本并按原标识重放时，它们才会重新入库。

**验证边界**　`QFile::flush()` 没有提供断电持久性保证。下述测试只覆盖写进程异常终止。SQLite 基线启用 WAL 和 `synchronous=FULL`，两种模式的持久性设置不同。

## 验收与复现

| 检查 | 通过数 |
|---|---:|
| Windows MSVC Release 全量 CTest | 15/15 |
| WSL2 GCC Release 全量 CTest（含强杀恢复） | 17/17 |
| WSL2 ASan + UBSan 核心与存储测试 | 7/7 |
| WSL2 TSan 核心与存储测试（忽略未插桩库，范围见下文） | 7/7 |

Windows 和 WSL2 均完成了分块后端的单轮百万点基准，并使用模拟数据验证监控端的分块写入与正常退出。

[一致性测试](../tests/storage_tests.cpp) 将固定种子生成的 32,768 点分成 128 批乱序写入。关闭重开后，两种存储各跑 100 组相同的 60 秒窗口，每组包含单测点及多测点查询，共 200 条查询。部分窗口增加设备过滤或行数上限。结果与内存参考逐字段核对，全量 CSV 也逐字节比对。另测并发快照、跳过无关块和命中损坏块时报错。

[截断测试](../tests/chunk_store_tests.cpp) 分别在批次头、数据区和提交标记截断，检查隔离文件、完整前缀和重放结果。[Linux 强杀工具](../apps/bench/chunk_crash_check.cpp) 使用临时目录，只向自己启动的写入子进程发送 SIGKILL。子进程先提交 8 批共 4,096 点，再用该进程自己的文件大小限制制造一次未完成的追加。父进程在子进程仍持有写锁时强杀它，随后重新打开文件。

```text
SIGKILL: 4096 confirmed rows recovered, 4096 tail bytes isolated, 8192 unique rows after replay
```

以下命令在 WSL2 的 ext4 仓库根目录运行。单轮基准用于验证读写和查询一致性。正式性能对比留到 W10。

```bash
cmake --preset linux-gcc-release
cmake --build --preset linux-gcc-release -j4
ctest --preset linux-gcc-release --timeout 150
TMPDIR="$PWD" ./build-linux-release/apps/bench/chunk_crash_check
./build-linux-release/apps/bench/bench --storage chunk --output build-linux-release/w9-chunk --rounds 1
./build-linux-release/apps/bench/bench --storage sqlite --output build-linux-release/w9-sqlite --rounds 1
```

### 内存与线程检查

```bash
targets="core_tests storage_tests chunk_store_tests chunk_codec_tests storage_writer_tests sqlite_store_tests alarm_store_tests"
suite='^(core_tests|storage_tests|chunk_store_tests|chunk_codec_tests|storage_writer_tests|sqlite_store_tests|alarm_store_tests)$'
cmake --preset linux-gcc-asan
cmake --build --preset linux-gcc-asan --target $targets -j4
ASAN_OPTIONS=halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --preset linux-gcc-asan -R "$suite" --timeout 180 --output-on-failure
cmake --preset linux-gcc-tsan
cmake --build --preset linux-gcc-tsan --target $targets -j4
TSAN_OPTIONS=ignore_noninstrumented_modules=1:halt_on_error=1 \
  setarch x86_64 -R ctest --preset linux-gcc-tsan -R "$suite" --timeout 180 --output-on-failure
```

本机 GCC 11 的 TSan 运行库可跟踪 `pthread_cond_timedwait`，缺少 `pthread_cond_clockwait` 的拦截器。写入测试使用系统时钟限制测试本身的等待时间，在收到追加通知后再检查提交计数。生产代码仍使用单调时钟判断 200 ms 批次等待时间。

沿用 [W3 的检查范围](w3_w4_verification.md)，仅对测试进程使用 `setarch x86_64 -R`。未过滤运行时，系统 `libQt6Test.so.6+0x2c7ab` 仍会报告重复加锁。上述 TSan 命令忽略未插桩库，结论仅适用于已插桩的项目代码。
