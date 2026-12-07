# ESP32 Agent Desk 主机桥接

先用虚构回放验证传输和板端画面，再接 DSH。HTTP 只监听本机 IPv4 回环；设备输出可显式选择 USB 串口，或按 [Windows BLE 指南](#7-windows-ble) 选择单个设备地址。桥接不会写 DSH 配置、保存事件，也不能从屏幕回答问题或批准操作。

## 1. 回放：无需 DSH

在项目根目录运行。Python 3.10+；仅实际使用串口时安装 pySerial：

```powershell
python -m pip install -r host/requirements.txt
python -m host.replay --port COM7 --scenario lifecycle
python -m host.replay --port COM7 --scenario link
python -m host.replay_wire --port COM7 --diagnostics
```

- `lifecycle`：空闲 → 思考／压缩 → 运行测试 → 等待确认／回答 → 修改文件 → 完成 → 空闲；另有一次独立错误。完成后 `dn` 增加一次并在之后的帧保持；`bi` 本次回放不变。选 `all`（默认）依次回放链路与状态。
- `link`：先只发心跳，验证「已连接、无 DSH 画面」；再发等待态；随后只发心跳超过状态超时，再停发一切超过链路超时；恢复后先只有心跳，最后送出空闲快照。请用默认 `--speed 1` 检验板端真实超时。
- `replay_wire`：先停其他发送程序，等板端显示「未连接」再开始。发送分片 UTF-8、CRLF、粘包、坏 JSON、未知类型或状态、超长行和桥接实例变化，核对随后合法帧是否恢复，以及 `bi/dn` 是否只在新边沿播放；用 `--no-serial --diagnostics` 可仅查看九个虚构步骤。
- 无板验证可用 `python -m host.replay --no-serial --diagnostics --scenario lifecycle --speed 100`。`--diagnostics` 只输出与串口一致的 UTF-8 JSONL，不打印原始事件或会话标识；`--no-serial` 不导入 pySerial。
- 程序独占一个串口，关闭其他串口监视器（也不要同时运行回放与桥接）。默认 115200、8N1、无流控。打开失败、断线或短写时隔 2 秒重试同一系统端口，恢复即发心跳和状态；如果系统重插后改了 COM 号，停止并用新端口重启。

## 2. 可选：接入本机 DSH

桥接有两种启动方式，二者互斥：`127.0.0.1:8765` 同一时刻只允许一个监听者。

### 2.1 由 DSH 插件托管（推荐）

本仓库的 Host bundle 自带「Agent-Desk」设置页：加载 bundle 后打开 **设置 → Agent-Desk**，勾选「启用桥接」并保存，插件就会按设置启动 `python -m host.bridge`；DSH 退出时子进程随之结束，不必再手动跑命令。串口、诊断日志、Python 路径、重启和最近 80 行子进程日志都在同一页。详情见 [dsh-relay/README](<dsh-relay/README.md>)。

### 2.2 手动启动（回放与排障）

验证时推荐另开终端并用无板模式；手动运行期间请关闭设置页里的「启用桥接」，否则插件会提示端口已被占用。

```powershell
python -m host.bridge --no-serial --diagnostics
# USB 已经验证后，可以改用：
python -m host.bridge --port COM7
```

本仓库提供一个可选 Host bundle，针对已安装的 DSH `0.2.2-rc.5` 文档和运行时代码实现；不是 Claude 兼容 hook，也不会自动安装。安装或启动前确认目标 profile，建议先选单独的测试 profile。加载 bundle 后需要**重启一次 DSH**（重建 Loader 条目）才能在设置里看到「Agent-Desk」页。以下是为用户提供的显式安装/卸载命令；不是运行桥接所需的自动操作：

```powershell
# dsh 是与目标 Host 同一安装、同一 DSH_HOME 的 CLI；使用绝对 file: 路径。
$bundle = (Resolve-Path .\host\dsh-relay).Path -replace '\\','/'
dsh plugin --profile <测试-profile> add "file:$bundle"
# 结束验证后：
dsh plugin --profile <测试-profile> remove @local/agent-buddy-dsh-relay
```

安装后让目标 Host 使用该 profile 加载 bundle（不只是刷新浏览器），再在新会话里短时开始并完成一轮。若目标 Host 不是 `0.2.2-rc.5`，先验证原生 API，不要豁免版本。真实 COM 模式下，`ds` 要求 relay v0.2 的 `host_status` 心跳：只有 Python 时仍发 `ping` 和可用的 `pc` 帧，不发「空闲」`ds`；已有 DSH 状态在板端过期。桥接和 relay 应成对升级，回放和独立探针不受此限制。

桥接只绑定 `127.0.0.1:8765`，接收 `POST /event` 的严格版本 1 envelope（参见下表）。默认信任本机原生进程，拒绝浏览器 `Origin`、非回环 `Host`、非 JSON、额外字段及超过 512 字节的请求。若不信任其他本机进程，在启动 DSH Host 与 Python 的环境中设**相同的**随机 `AGENT_BUDDY_RELAY_TOKEN`（16–128 位字母、数字、连字符、下划线；不写进 profile，也不显示）。不要把监听端口用代理开放到网络。若改端口，Python `--listen-port` 必须与 Host 插件的 `port` 一致。

| 原生来源 | 仅传递的归一化事件 |
| --- | --- |
| `session/event` 中的 turn start/end | `turn_start(turn_id)`、`turn_end(turn_id,outcome)`；仅 `completed` 与 `error` 分别进入完成与失败，`aborted` 归为取消，其余安全退回空闲 |
| tool call/result | `tool_start(turn_id,id,tool)`、`tool_end(turn_id,id)`；匹配调用而非检查其输出，不从工具名、参数或失败结果推断等待或轮次失败 |
| `approval/request`、`user-questions/request`，及 `userQuestions` 投影里仍可回答的 `continued` | `wait_start(id,kind)`（`approval`/`question`）、`wait_end(id)`；只有确认的权限／问题生命周期才触发等待 |
| compaction start/end、session disposed | `compact_start(id)`、`compact_end(id)`、`session_end`；压缩结果错误不是轮次失败 |

每条生命周期消息有 `v`、`event`、`session_id`（relay 本次生命周期随机别名）、`seq`（单会话递增）。匹配用的不透明 `id` 是随机值或仅当前 relay 能计算的带密钥摘要。只观测顶层会话，不传原生 ID、提示词、回答、项目名、文件路径、工具参数或结果。桥接和 relay 均不落盘；relay 不启动网络代理，不重播生命周期事件，不阻塞 DSH。端口不可达或排队满时可丢事件，不保证捕捉极短状态；桥接迟启动或重启后应开新轮验证。

`host_status` 是独立的 3 秒心跳，不带会话别名。它只包含 relay 本次运行的随机标识、本地日期、可选 Token 总数、可选余额整数分和币种。v0.3 增加 `token_history`（过去六日及今日、按本地自然日，从左到右）与 `balance_history`（2–16 个本次 relay 实际读到的同币种余额快照，约 60 秒一次，仅内存，不追溯重启前的数据）。`metrics: false` 或服务不可用时，缺值不补假曲线。余额走 DSH 自带账户服务；Token 是本机 profile 的已记录会话计量，不是账单。

## 3. 聚合与串口契约

优先级：等待 > 正在运行的工具 > 短工具显示保留 > 思考/压缩 > 轮次出错 > 完成 > 空闲。同优先级用最近有变化的顶层会话；`sessions` 是可见活动会话数。完成保留 5 秒，错误 6 秒，无活动的思考／工作／压缩 15 分钟兜底回到空闲，等待最长 2 小时，无活动会话保留 3 小时。所有标签均是固定中文枚举；串口不传 relay 的会话别名或 turn ID。

最后一个工具若在 1 秒内结束，桥接在该轮仍进行时额外保留 2 秒「工作中」；工具开始和结束即使都落在两次串口快照之间，也能发出工作状态。实际运行中的工具和等待始终优先。同一会话进入等待、换轮、结束或关闭会清除保留，不延迟完成或报错；长工具结束不延时。这只改变 Python 桥接的显示聚合，不改串口协议，已有设备只需重启 Python 桥接，无需重刷或重装 relay。

USB 和 BLE 都使用 JSONL：每行一个 UTF-8 JSON 对象，LF 分帧、单行载荷最多 2048 字节；每 2 秒 `ping`，有效 `ds` 变化即发且至少每 5 秒重发。有统计值时 `ds` 附带 `tok`（非负整数）、`bm`（有符号整数分）及 `bc`（1=CNY、2=USD；与 `bm` 成对）。`th` 和 `bh` 分别是可选的 Token／余额历史，最后一项和对应当前值一致；`th` 中未知日为 `null`，真实 0 不省略。示例：

```jsonl
{"t":"ping","now":1795268700,"tz":28800}
{"t":"ds","state":"working","label":"运行测试","tool":"test","sessions":1,"dn":8,"bi":41209,"ld":1795268680,"now":1795268700,"tz":28800}
```

`bi` 识别 Python 桥接实例，`dn` 仅累计桥接观察到的本实例 DSH `completed` 轮次，用于边沿去重，不是今日统计、测试通过数或任务成功数；失败、取消、未知原因不增加。`ld` 是观察到最近此次正常闭合的本地系统 Unix 秒数（`0` 表示未知）；`now/tz` 是主机 Unix 秒数和 UTC 偏移秒数。

### 3.1 工位主页的 PC 遥测（Windows）

`host.bridge` 默认每约 2 秒经同一串口发布顶层 JSONL，例如 `{"t":"pc","cpu":24,"ram":61,"gpu_temp":52}`，无需 DSH 在线。`cpu` 和 `ram` 是 `0..100` 的整数百分比，`gpu_temp` 是 `-40..150` 的有符号整数摄氏度。缺字段表示保留该项，显式 `null` 表示收到即清除。CPU 由两次 `GetSystemTimes` 的差值计算（首帧无基准，发送 `null`；超过 64 个逻辑处理器时仅涵盖调用线程所在的处理器组），RAM 读取 `GlobalMemoryStatusEx` 的物理内存使用率。回放程序不发送真实 PC 数据。

在 Windows 上，GPU 温度在后台用 NVIDIA 驱动自带的 `nvidia-smi` 读取第 0 块 NVIDIA GPU，不需要装软件、提权或在 DSH 里选传感器。无 NVIDIA 驱动、不支持测温、查询失败、超时或缓存超过约 4 秒时，发送 `"gpu_temp":null`，不影响 `ping`、CPU 或 RAM。新版固件和桥接都要更新，固件更新后重启桥接即可。

**仅兼容旧固件：** `--lhm-sensor-id` / `AGENT_BUDDY_LHM_SENSOR_ID` 保留，仍可发送独立的旧 `temp` 字段。旧固件只识别 `temp`，新固件只识别 `gpu_temp`，两种来源互不回退。如果只用新固件，无需开启 LibreHardwareMonitor；若保留给旧固件使用，其 Web Server 应只监听 `127.0.0.1:8085`，并在启动 DSH Host 与 Python 的环境中设好传感器 ID 后重启 DSH，让插件启动的桥接继承该变量。

### 3.2 主页的 Git 待推送遥测

通过 **DSH 设置 → Agent-Desk → 待推送卡 · Git 仓库** 填本地 Git 工作树根目录（留空关闭），或在手动启动命令添加 `--git-watch-dir "D:\Projects\my-repo"`。需要本机有支持 `--no-lazy-fetch` 的 Git。桥接只读所选目录当前分支与本地上游引用的差集，不扫描其他工作树，不检测未提交文件，不访问 GitHub，不执行 `fetch` 或 `push`。上游没更新时以本机所知为准；即使已分叉，也只数当前分支独有的提交。

`git.push` 是独立的 USB 快照，例如 `{"t":"git.push","state":"ok","ahead":3,"repo":"my-repo","branch":"main"}`。`ahead` 为无符号 32 位整数，名称用有长度上限的可打印 ASCII（无法显示的字符替为 `?`），不传仓库完整路径、远程地址或提交信息。非 `ok` 只发 `t/state`：`no_upstream`（未配置）、`unknown`（读不到本地上游、detached、空仓库或查询失败）、`disabled`（未选仓库）。桥接约每 4.5 秒采样、每 2 秒发快照；板端独立处理，不依赖 DSH 心跳。启用此卡需要更新桥接及固件；使用设置界面时还需更新相应的 DSH bundle。

### 3.3 主页耳机遥测（Windows）

`host.bridge` 自动从 Windows 已连接的蓝牙设备中选择耳机（不把仅配对当成已连接）。如有多副耳机或型号未被自动识别，可在启动桥接的 PowerShell 中设置 `$env:AGENT_BUDDY_HEADSET_NAME = 'Windows 显示的耳机名称'`，按完整名称匹配；由 DSH 托管时，在启动 DSH 的环境中设置并重启，使桥接继承该值。无需管理员权限或额外 Python 库。耳机采样器启动时会在项目内创建独立的 `build-headset-*` 编译临时目录，退出后清理；项目只读时回退到 Windows 默认临时目录。若桥接日志出现 `Windows sampler stopped; retrying`，说明耳机采样器退出了，不代表开发板的 BLE 连接掉线。

约每 1 秒发送 `{"t":"headset.conn","state":"connected"}`（另有 `disconnected` / `unknown`），连接后约每 15 秒测电量 `{"t":"headset.battery","pct":76}`，每 100 ms 测选定耳机播放端点的峰值 `{"t":"headset.audio","level":4}`（0–7）。Windows 电量先读设备的 `System.Devices.BatteryLife`，该字段缺失时再尝试 Windows 蓝牙驱动在同一设备节点上提供的百分比。两路都缺值或播放端点无法匹配时，对应读数为 `null`，不会伪装成 0。只传状态、百分比与音量档，不传设备名、标识、原始音频或麦克风数据，也不依赖 DSH relay。可用 `python -m host.bridge --no-serial --diagnostics` 查看；如托管桥接已运行，应先停它，避免争用同一监听端口。

### 3.4 主页空气质量预报

在 **DSH 设置 → Agent-Desk → 空气质量 · 城市** 手动搜索并选择城市，保存后由电脑查询 [Open-Meteo Air Quality API](https://open-meteo.com/en/docs/air-quality-api)。板端 **设置 → 卡片** 可选「空气质量」加入主页。USB 和 BLE 接收相同数据，板子不用联网。手动桥接时成对传入 `--air-lat <纬度> --air-lon <经度>`；不传则关闭，不会自动定位。Windows 上更新桥接后，用启动桥接的同一 Python 重新安装 USB 或 BLE 的 requirements，以取得 `tzdata`。

- 「今日」「明日」按所选城市时区划分。AQI 使用所选日内 Open-Meteo 模型预报的最高小时美国 AQI；不是监测站实测。右侧 PM2.5 为当日有效小时的平均质量浓度（µg/m³，截断到一位小数）。有效小时不足当日 75% 时仍可显示平均值，但数字框不着色；覆盖率足够时，使用 [EPA 24 小时 PM2.5 阈值](https://aqs.epa.gov/aqsweb/documents/codetables/aqi_breakpoints.html)，不跟随综合 AQI 的颜色。
- 桥接通常每 30 分钟更新；数据最长保留 60 分钟，且不跨当地午夜。未选或清除显示「未选」；已经选城但缺测或过期显示「暂无」。若清除时桥接已断开，板端无法收到清除消息，旧值最迟在原有效期结束时消失。
- `air.quality` 是独立快照，不依赖 DSH 心跳，例如 `{"t":"air.quality","aq":{"selected":true,"ttl":900,"today":[128,80,1],"tomorrow":[74,220,2]}}`。两行依次为综合 AQI、PM2.5 的十分之一单位整数、PM2.5 的独立级别（1–6）；字段缺失用 `null`。`ttl` 为自接收起的有效秒数，最小 0、最大 3600；不传城市名、坐标或搜索记录。

## 4. 无板回归验证

```powershell
python -B -m unittest discover -s host -v
```

测试覆盖事件校验、优先级、并发工具、等待超时、去重计数、真实 HTTP 回环校验和模拟串口重连。插件的监督器与设置页另有 Node 测试（会真实启停一个 Python 桥接，占用 18765–18769 端口）。注意：沙箱环境禁止带管道的子进程（`spawn EPERM`），所以这套测试需要在允许子进程的会话里运行：

```powershell
node host/test_bridge_plugin.mjs
```

客户端包由源码构建，改动 `client/client-source.js` 或 `client/ui.css` 后必须重新生成：

```powershell
node host/dsh-relay/client/build.mjs
```

另可用 Desktop 的 Node 执行模式运行**内存原生服务**探针，需设置 `$env:DSH_NODE_EXECUTABLE`（Desktop 可执行文件路径）和 `$env:DSH_INSTALL_DIR`（安装的 `@deepseek-ai/dsh` 包路径；也可作为脚本参数）。在一次性终端运行：

```powershell
$env:ELECTRON_RUN_AS_NODE = '1'
& $env:DSH_NODE_EXECUTABLE host/probe_native_relay.mjs $env:DSH_INSTALL_DIR
```

该探针加载已安装 Cordis、SessionStore、ProjectionRegistry、ApprovalService 和 UserQuestionService，使用虚构输入和内存会话，验证真实回调和 relay HTTP 包；不打开 Desktop UI，不读写 profile，不连模型、不要求板子。它不能代替选定 profile 的人工接入验证和板端实测。

## 5. 复现隔离原生工具轮次

设置同样的两个 DSH 环境变量，运行 [轮次探针](<probe_board.py>)：

```powershell
python -B -m host.probe_board
# 可选：板端先刷单线抓取版并停留在亮屏的工位页（不要开其他串口程序）
python -B -m host.probe_board --port COM6
```

这里由已安装的 DSH 原生轮次与工具执行器发出开始、工具调用、工具结果和结束事件；只替代了模型输出及测试工具内容。探针使用临时回环端口及临时鉴权，不写 Desktop profile。接板时要求实际返回 `thinking → typing → happy`，不只是确认串口写入成功；结束后关闭串口。

## 6. 复现桥接进程重启

```powershell
python -B -m host.probe_restart
# 可选：先重启单线抓取版并保持在亮屏工位主页；探针启动后不拔 USB、不重启板子
python -B -m host.probe_restart --port COM6
```

[重启探针](<probe_restart.py>)真实启停两个独立的 `host.bridge` 进程，使用虚构的白名单 HTTP 事件核对完成计数、实例号和板端动画。指定串口时，探针独占 COM，原样转发桥接进程输出的业务 JSONL，同时读取板端数字记录。它不修改日用 DSH，也不代替拔插串口测试。验证后用默认固件刷回正式版。

## 7. Windows BLE

ESP32-S3 作为 BLE 外设，电脑通过 GATT 写入和 USB 一样的 UTF-8 JSONL。这里不是经典蓝牙串口：Windows 不会为它创建 COM 口。需要 Windows 10 22H2 或 Windows 11、支持 BLE 的蓝牙适配器和 Python 3.10+，不用配校园网或路由器。板端默认固件支持 USB 和 BLE；在电脑端按需选一种传输。

### 7.1 编译和烧录默认固件

在 ESP-IDF 5.5 环境中，从仓库根目录执行（把 `COM7` 换成板子的**烧录端口**），或用 VS Code ESP-IDF 扩展的 Build / Flash 按钮：

```powershell
idf.py -B build-agent-desk build
idf.py -B build-agent-desk -p COM7 flash
```

以上命令和仓库的 VS Code 配置都使用 `build-agent-desk`，产物为 `ESP32_Agent_Desk.bin`；USB 和 BLE 不需要分别构建。工程改名或移动后请使用新的构建目录，不要复用含旧路径的 CMake 缓存。默认构建加载 [基础设置](<../sdkconfig.defaults>) 和 [BLE 预设](<../sdkconfig.ble>)；后者关闭 LVGL 的 IRAM 绘图加速，为 BLE 控制器腾出指令 RAM。旧工作区若仍有 USB-only 的本地 `sdkconfig`，需先迁移它，或把它移出工程作备份后重建，让 ESP-IDF 重新生成配置；重建后请重新应用所需的自定义项。不用在 `menuconfig` 中设置配对码。烧录后板子要保持供电，不必用 USB 传业务数据。

#### 记录编译和烧录

要让工位左侧负一屏的「本地固件」显示电脑记录，请在项目根目录、已启用 ESP-IDF 的终端中用以下命令（把 `COM6` 换成实际烧录端口）：

```powershell
python -m host.firmware_record build
python -m host.firmware_record flash -p COM6
```

第一条只在编译成功后记录构建指纹；第二条烧录已有产物，不会替你编译，只在写入成功后按板子的 eFuse 基础 MAC 记录时间。可加 `--app-only` 只烧应用，或用 `-b 460800` 指定波特率。常规 `idf.py` / VS Code 的 Build 和 Flash 仍可用，但不会更新这些记录。

重启已更新的主机桥接后，USB 和 BLE 都会发送记录。屏幕显示指纹的前 8 位，实际比较完整指纹；收不到新记录约 10 秒后显示「离线」，不再判定一致性。烧录时间按电脑本地时区显示。桥接只发送最近烧录的四块板的时间；没有当前板子的记录时显示「未记录」。

默认记录保存在构建目录。如果用 `-B` 指定其他构建目录，启动桥接时也要用 `--firmware-manifest` 指向该目录里的 `firmware-record.json`。

#### 线上固件检查与发布

「线上固件」由电脑上的桥接访问 [GitHub Releases](https://github.com/Yutai233/esp32-agent-desk/releases)，再经 USB 或 BLE 转发结果，板子不需要联网。桥接启动时检查，成功后约每 6 小时复查；出错时保留上次成功结果并自动重试，不会下载固件包或烧录。页面只认可同时附有兼容固件包和清单的正式版；只有源代码、没有固件附件的 Release 不参与比较。平常本地构建标为开发版本，不冒充正式版。

发布者把改动提交并推送后，为发布提交创建并推送 `vX.Y.Z` 格式的新标签（每段 0–999、无前导零）。[GitHub Actions 发布流程](<../.github/workflows/firmware-release.yml>)会用 ESP-IDF 5.5.6 构建 Waveshare ESP32-S3-Touch-AMOLED-2.16 固件（不含本地结束提示音），生成带手动烧录说明的 ZIP 和 `firmware-manifest.json`，仅创建**草稿**。先检查附件、说明和目标板，再手动发布；草稿不会出现在设备上，已有 Release 不会被覆盖。

### 7.2 找地址、配对并回放

1. 换电脑时，先退出旧电脑上的 ESP32 Agent Desk 桥接；如果 Windows 还占着物理连接，就在旧电脑上断开板子。板子同一时间只接一个 BLE 客户端。
2. 在板子上打开 **设置 → 连接 → 配对新电脑**。60 秒内到 **Windows 设置 → 蓝牙和设备 → 添加设备 → 蓝牙**，选择屏幕上的 `Agent Desk XXXX`，输入板子显示的六位配对码。超时后在板上重新开始。普通 GATT 外设没出现在添加列表时，可把 Windows 的「蓝牙设备发现」切到「高级」再试。桥接不会代为配对。
3. 在项目根目录安装 BLE 依赖并查地址。默认 UART0 启动日志会打印 `Agent Desk XXXX [AA:BB:CC:DD:EE:FF]`；也可用下面的扫描命令找正在广播 ESP32 Agent Desk BLE 服务的板子。如果 Windows 配对后暂时占着连接，等它释放后再扫描；有多块板时，按屏幕名称核对。

   ```powershell
   python -m pip install -r host/requirements-ble.txt
   python -c "import asyncio; from bleak import BleakScanner; from host.ble_transport import SERVICE_UUID; print(asyncio.run(BleakScanner.find_device_by_filter(lambda _, adv: SERVICE_UUID in adv.service_uuids, timeout=8)))"
   ```

4. 确保没有其他桥接或回放在往板子发数据，把下面的地址替换成你查到的地址。`lifecycle` 检查鲸娘和页面能否跟随虚构状态，`link` 检查无数据、离线与恢复；还可重启板子，观察桥接能否连回。

   ```powershell
   $addr = 'AA:BB:CC:DD:EE:FF'
   python -m host.replay --ble $addr --scenario lifecycle
   python -m host.replay --ble $addr --scenario link
   ```

已配对的电脑平时重连不需要打开配对窗口。在板端 **设置 → 连接** 向上滑动，可在「配对清单」查看板子保存的 BLE 地址和已用名额；列表是已保存的配对，不代表电脑当前在线，也不显示 Windows 电脑名。板子最多保存 3 条配对记录，满了不会自动顶掉旧记录。板上的 **清除配对 → 确认清除** 会移除板上保存的所有蓝牙配对，不会重置亮度、卡片等其他设置。清除后，在 Windows 中也移除之前配对的设备条目，再从板上的「配对新电脑」重新开始。

蓝牙改名不改变板子的地址或配对数据。Windows 或旧版 DSH 扫描面板可能仍显示旧名称；按地址核对即可，不用为了改名先清除配对。

连上后，板端要求认证加密的写入才能接收业务数据；仅在 Windows 配对不会切走 USB。BLE 桥接握手成功后接管输入，正常关闭或 BLE 断连后释放给 USB；重新连接从完整行开始，不接着发送断线前的半行。使用 `--ble` 时不要同时给同一块板跑 USB 桥接，它们不是两路合并，也不是双发热备。

### 7.3 接入真实数据

推荐用 **DSH 设置 → Agent-Desk → 连接方式 → 蓝牙 (BLE)**。使用已安装 BLE 依赖的 Python，点击「扫描设备」并选中板子（也可手输地址），开启「启用桥接」并保存。具体见 [插件设置](<dsh-relay/README.md#settings-page>)。换电脑仍要在 Windows 配对一次；插件不读取 PIN。

也可手动运行 `python -m host.bridge --ble $addr`。先关闭插件托管的桥接，避免两份进程争用 `127.0.0.1:8765`；关闭托管不会停止 relay。手动桥接不依赖 DSH 就能发心跳和可用的 PC 遥测，但要显示真实 DSH 状态，仍需 Agent-Desk 插件提供事件和 `host_status`。
