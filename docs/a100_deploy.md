# A100 服务器部署与 SSH 隧道

[v1.0 Windows 使用说明](windows_release.md) · [存储选择与恢复](w9_storage.md)

服务器运行 `node_agent`，本地电脑运行 Qt 监控端。以下步骤使用普通用户权限。示例中的 `user@gpu-server` 请替换成实际账号和分配到的 GPU 节点。集群有作业调度器时，在获准使用 GPU 的作业环境中启动代理，确认 SSH 转发的终点也是该节点。

## 1. 在服务器检查环境

```bash
cmake --version
c++ --version
nvidia-smi -L
nvidia-smi --query-gpu=index,temperature.gpu,utilization.gpu,memory.used,memory.total,power.draw --format=csv
```

需要 CMake 3.22+ 和支持 C++20 的编译器。可以使用集群提供的编译器模块。代理从 `/proc` 读主机指标，调用 `nvidia-smi` 获取当前环境可见的 GPU 数据。若 GPU 查询失败，先核对作业分配、驱动和 `PATH`。主机仍可上线，但缺少字段的告警规则无法持续判断。

## 2. 在用户目录构建并启动

```bash
git clone --branch v1.0 --depth 1 https://github.com/song-leaf724/IndustrialMonitor.git
cd IndustrialMonitor
cmake -S apps/node_agent -B build-agent -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build-agent -j2
./build-agent/node_agent --host 127.0.0.1 --port 19090 --interval-ms 1000
```

若计算节点无法连接 GitHub，可先在本地取出同一版本，将 `apps/node_agent` 整个目录上传并保留相对路径，再从工程根目录执行构建命令。独立构建无需 Qt。保持代理进程运行，在其终端输入 `quit` 可停止。

## 3. 在本地建立隧道

在本地终端运行以下命令，并在监控期间保持该终端打开。

```bash
ssh -N -o ExitOnForwardFailure=yes -L 127.0.0.1:19090:127.0.0.1:19090 user@gpu-server
```

前一个端口属于本机，后一个端口属于远端。若本机 19090 已被占用，把第一个端口改为 29090，下一步也用 `--port 29090`。若通过登录节点中转，在 SSH 命令中加入 `-J user@login-server`，目标仍填 GPU 节点。遥测协议没有内置鉴权和加密，请保留回环监听。

## 4. 在本地查看并核对

按 [README](../README.md) 构建监控端。在本机仓库根目录另开终端，使用同一套 Qt 环境启动。

```bat
build-win-debug\apps\monitor\monitor.exe --source node --host 127.0.0.1 --port 19090 --db build-win-debug\a100.db
```

- 确认节点 `local` 在线，GPU 索引、显存总量和温度与服务器查询结果相符。指标反映整张 GPU 的状态，共享卡上的其他作业也会影响读数。
- 点击「历史记录」，输入完整测点 ID，例如 `local.gpu0.temp`。等待一批样本提交后查询并导出 CSV。重启时使用相同的数据库路径。
- 中断隧道时，监控端会重试连接，正在报警的事件以「数据中断」结束。恢复隧道后观察新样本和告警重新计时。采集中断期间没有服务器端补录。
- 数据库和 CSV 都保存在监控电脑。长时间采集需保持监控端和隧道运行，并检查本地磁盘空间。正常退出时先关闭监控端，再关闭隧道和代理。

## 验证范围

v0.3 已在 Windows 监控端与 WSL2 代理间联调。使用一张 RTX 4050 和三张模拟卡，在模拟卡上分别注入过热、显存占用过高和空转，观察到三个事件，清除故障后均显示「已恢复」。尚未在实验室 A100 上进行长期采集。
