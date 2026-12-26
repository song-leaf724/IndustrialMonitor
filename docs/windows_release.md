# Windows x64 Release

发布包包含监控端 `monitor.exe`、Modbus TCP 模拟器 `simulator.exe`、存储基准 `bench.exe`、队列延迟测试 `queue_latency.exe`、分块校验 `chunk_check.exe`、示例 JSON、Qt 运行库及插件、MSVC x64 应用本地运行库和项目许可证。Linux 节点代理独立在 Linux 上构建和运行。

## 构建与打包

从项目根目录在 Visual Studio 2022 x64 开发者 PowerShell 中执行。构建环境使用 CMake 3.22+、Ninja、MSVC 和 Qt 6.8.3 `msvc2022_64`，需要 Qt SerialBus、SerialPort 和 QSQLITE。路径按本机安装位置调整。

```powershell
$qt = 'D:\Qt\6.8.3\msvc2022_64'
cmake -S . -B build-win-w10 -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qt"
cmake --build build-win-w10
ctest --test-dir build-win-w10 --output-on-failure
.\scripts\package_windows.ps1 -BuildDir build-win-w10 -QtBin "$qt\bin" -OutDir 'out\IndustrialMonitor-win-x64'
```

脚本从开发者环境的 `VCToolsRedistDir` 读取运行库，也可通过 `-VCRedistDir` 指定包含 `x64\Microsoft.VC*.CRT` 的目录。成功时，新目录、同名 ZIP 和 `.zip.sha256` 会出现在指定位置。重复打包请使用新的输出名。打包步骤可重复执行，ZIP 哈希用于校验这一份产物。

打包时，脚本从运行路径移除开发工具和 Qt/QML 环境变量，检查打包后的模拟器和基准程序可启动。在 SQLite、分块两种模式下分别运行监控端，确认 mock 数据提交量大于零，退出时无待写入、拒绝或失败记录，且存在非空数据文件。失败的中间目录保留用于诊断，包含已生成的日志。

Qt 安装提供 SBOM 时，脚本将其复制到 `qt-sbom`。对外分发前按所用许可证准备依赖的许可证和第三方声明，可通过 `-QtNoticesDir` 将已准备好的材料带入发布包。

## 解压与运行

目标环境为 Windows 10 1809 或更新版本的 x64 桌面系统，含系统 UCRT。完整解压 ZIP 后，从解压得到的目录运行命令，保留 DLL、插件和配置的相对布局。写入历史时使用当前用户有写权限的位置。

```powershell
Get-FileHash -Algorithm SHA256 .\IndustrialMonitor-win-x64.zip
```

将哈希与同名 `.zip.sha256` 中的值对照。进入解压后的包目录，用模拟数据查看监控界面，或选择分块后端。

```powershell
.\monitor.exe --config configs/demo_single_motor.json --source mock
.\monitor.exe --config configs/demo_single_motor.json --source mock --storage chunk
```

要演示 Modbus TCP，在两个 PowerShell 窗口中分别运行以下两行。示例配置连接本机 15020 端口。

```powershell
.\simulator.exe --config configs/demo_single_motor.json
.\monitor.exe --config configs/demo_single_motor.json --source modbus
```

运行 `.\bench.exe --help` 查看基准参数。以下命令在可写目录内执行，每次测试需指定新目录。

```powershell
.\bench.exe --storage chunk --output bench-chunk
.\queue_latency.exe --storage sqlite --output latency-sqlite
.\chunk_check.exe --block 256 --samples 65537
```
