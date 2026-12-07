# ESP32 Agent Desk

一个基于 ESP32-S3 的桌面 Agent 工位助手。小鲸娘映射 Agent 状态，通过萌萌音效提醒用户任务完成/请求确认。屏幕还能显示电脑状态、Git 待推送、Token 用量和账户余额。**Agent 在电脑上运行**，ESP32 的默认固件同时支持 USB 和 [Windows BLE](<host/README.md#7-windows-ble>)，不需要把板子接入 Wi‑Fi。

目标板为 **Waveshare ESP32-S3-Touch-AMOLED-2.16**（480×480 CO5300 QSPI、CST9220/CST9217 触摸、16 MB Flash / 8 MB PSRAM）。

## 功能预览

| 真机实拍：工位主页（蓝牙连接） | 真机实拍：DSH 详情 | 真机实拍：设备监控 |
| --- | --- | --- |
| <img src="docs/screenshots/agent-desk-hardware-home.jpg" width="300" alt="工位主页：鲸娘处于思考中，右侧显示电脑状态、耳机和 Token 用量"> | <img src="docs/screenshots/agent-desk-hardware-detail.jpg" width="300" alt="DSH 详情页：当前任务状态、账户余额和近七日 Token 用量"> | <img src="docs/screenshots/agent-desk-hardware-devices.jpg" width="300" alt="设备页：最近五分钟的 GPU 温度、CPU 占用和内存占用"> |

| 真机实拍：USB 连接 | 桌面预览：卡片设置 |
| --- | --- |
| <img src="docs/screenshots/agent-desk-hardware.jpg" width="300" alt="USB 连接的 ESP32 实机，工位显示思考中、电脑状态、耳机和 Token 用量"> | <img src="docs/screenshots/agent-desk-cards.png" width="300" alt="卡片设置页：可选卡片和三个主页槽位"> |

## 现在能做什么

- 默认固件同时支持 USB Serial/JTAG 和 [Windows BLE](<host/README.md#7-windows-ble>)。用 ESP-IDF 正常 Build / Flash 就行，不必切换构建目录。两种传输共用同一套界面；板端「设置 → 连接」显示当前数据通道和蓝牙名 `Agent Desk XXXX`，下滑可查看已保存配对；也可限时配对新电脑或确认清除配对。
- 工位主页左侧是鲸娘，根据用户设备和Deepseek Harness的不同状态映射不同的鲸娘状态：例如蓝牙耳机播放→音乐鲸娘、GPU温度过高→swim鲸娘和图中的思考中→thinking鲸娘。
- 工位主页右侧默认依次是电脑状态、耳机、待推送等三个卡片，可在设置里替换或调整顺序，可调整项如**下文所示**。
- 在工位内容区向右划（避开顶部标签和可翻页卡片），打开左侧负一屏。默认的「线上固件」对比实机版本与 [GitHub Releases](https://github.com/Yutai233/esp32-agent-desk/releases) 上适配这块板的最新正式版；切到「本地固件」可查看电脑最近编译、实机当前运行的指纹和这块板的最近烧录时间。向左划或点右侧露出的工位即可关闭。[记录编译与烧录的方法](<host/README.md#记录编译和烧录>)；[线上检查与发布流程](<host/README.md#线上固件检查与发布>)。


### 提示音音量

设备的 **设置 → 音量** 位于「连接」与「卡片」之间，可独立设置「待确认」「本轮结束」「点击音」。音量从 0% 到 100%，每档 10%；0% 表示静音。松手后保存，重启仍保留。

- **待确认**：新版主机桥接只对权限确认请求发出提示。出现时响一次，仍未确认时约 5 秒、10 秒各提醒一次；回答后停止，普通提问和断线重连不补播。
- **本轮结束**：已在线的会话有新的本轮结束事件时响一次；开机或重连同步旧状态不播放。`finished` 音效取自 JiJiDown，仅供本地构建，公开仓库不包含它；见[音效素材说明](<main/audio/assets/README.md>)。
- **点击音**：切换页面、设置标签或有效按钮短按时响；点空白、滑动或拖动滑杆不响，播放其他提示音时也不插播。

### 主页卡片设置

打开设备设置，点顶部「卡片」标签（可横滑标签栏）。短按右侧槽位，再从左侧换卡；**长按右侧槽位**，可添加、排序或移除堆叠卡片，修改自动保存。三个槽位中最多一个可堆叠，最多放三张，卡片不可重复。

堆叠槽内左右滑动翻页：电脑状态和空气质量各占连续两页，缺数据也不跳页；滑到两端不循环，也不会误切主页。短暂离开主页会保留当前页，待机唤醒或重启回到第一张的首屏。可选以下卡片：

- **电脑状态卡**：首屏是「GPU 温度 / CPU 占用」，从卡内左滑显示「CPU 占用 / 内存占用」，右滑返回。页码不循环，滑到头也不会误进详情；从卡外开始的左滑仍按原来的规则导航。

- **蓝牙耳机卡**：主页耳机卡在默认布局位于右侧第二槽。已连接时左边显示带双耳柄图标的电量环

- **待推送卡**：选定的本地仓库当前分支有待推提交时，显示「待推送」、仓库名、分支和数量。在使用新版 bundle 的 **DSH 设置 → Agent-Desk → 待推送卡 · Git 仓库** 填写本地 Git 工作树的根目录；留空或待推为 0 时恢复原空槽。

- **空气质量卡**：按美国 AQI 分六级，左侧圆环显示 AQI 和两字评级；右侧显示日期与 PM2.5（µg/m³）。卡内左滑看明日，右滑回今日，不循环。先在 **DSH 设置 → Agent-Desk → 空气质量 · 城市** 搜索、选择城市并「保存并应用」，再在设备的「卡片」设置中把空气质量加入主页。未选城市显示「未选」；缺测或过期显示「暂无」。数据是 [Open-Meteo](https://open-meteo.com/en/docs/air-quality-api) 的模型预报，不是站点实测。[数据口径和隐私说明](<host/README.md#34-主页空气质量预报>)。

- **Token用量卡**：大字显示今日token，下方是7日Token用量柱状图。

- **账户余额卡**：大字号是账户余额，下方是余额变化曲线图。

## 接入 DSH：Agent-Desk 插件

要在实机上显示真实的 DSH 状态，请安装仓库自带的 [Agent-Desk 插件](<host/dsh-relay/README.md>)。插件在 DSH 设置中启动和管理本机 Python 桥接，再通过 USB 或 BLE 把状态发给 ESP32。它不转发提示词或回复。只看桌面预览不用装插件。

1. 下载或克隆**完整仓库**，不要只下载插件目录。准备 Python 3.10+。连接已烧录固件的 ESP32；使用实际串口时，在仓库根目录运行 `python -m pip install -r host/requirements.txt`。如果在设置中指定了其他 Python，请用同一个解释器安装依赖。
2. 当前 bundle `0.6.0`（含空气质量）支持 **DSH `0.2.2-rc.5`**。用与目标 DSH 相同安装及 `DSH_HOME` 的 `dsh` CLI，在仓库根目录执行（把 `$profile` 的值改成实际使用的 profile 名称）：

   ```powershell
   $profile = '你的-profile-名称'
   $bundle = (Resolve-Path .\host\dsh-relay).Path -replace '\\','/'
   dsh plugin --profile $profile add "file:$bundle"
   ```

3. 重启 DSH，打开 **设置 → Agent-Desk**。使用 USB 时，用「检测串口」找到板子的 COM 口，打开「启用桥接」并保存。串口留空时只接收事件，不写入设备。不要同时运行另一个 Python 桥接；两者默认使用同一个本机端口。

### Windows 蓝牙配对

先给已烧录默认固件的 ESP32 供电，并打开电脑的蓝牙。

1. **板子上**：进入 **设置 → 连接 → 配对新电脑**，屏幕会显示设备名和六位配对码。
2. **电脑上**：在 60 秒内打开 **Windows 设置 → 蓝牙和设备 → 添加设备 → 蓝牙**，选中屏幕上对应的 `Agent Desk XXXX`，输入板子显示的配对码。超时就在板上重新开启配对。
3. **DSH 里**：先在仓库根目录用桥接所用的 Python 运行 `python -m pip install -r host/requirements-ble.txt`。再到 **设置 → Agent-Desk → 连接方式** 选「蓝牙 (BLE)」，点「扫描设备」选中板子，开启「启用桥接」并保存。回到板上的「设置 → 连接」可查看当前通道是否为 BLE。

找不到设备？先在 Windows 把「蓝牙设备发现」设为「高级」再试。更多排查步骤见 [Windows BLE 指南](<host/README.md#7-windows-ble>)。


## 模块边界

| 模块 | 职责 |
| --- | --- |
| [DSH 接入及 PC 桥接](<host/README.md>) | 原生事件适配 → 状态聚合 → USB 或 BLE 输出。虚构回放与真实接入共用输出层。 |
| [启动入口](<main/main.c>) | 初始化设备、接入和 UI；固件仍是单个 ESP-IDF 组件。 |
| [数据接入](<main/bridge/>) | USB 和 BLE 共用一个按行解析器，向 16 帧 FIFO 非阻塞投递；Git 只保留最新独立快照。 |
| [状态模型](<main/model/>) | DSH 链路、状态有效期与 `bi/dn` 边沿；PC 读数有效期和温度滞回。 |
| [UI 控制器](<main/ui/ui.c>) | 每 50ms 顺序处理最多 8 帧，只渲染当前页一次。 |
| [页面](<main/ui/pages/>) / [共用控件](<main/ui/widgets/>) / [字体](<main/ui/fonts/>) / [鲸娘](<main/ui/whale/>) | 页面持有布局与交互；共用控件负责绘制。鲸娘播放器、画布与资源独立，不依赖 USB 或 DSH 配置；实板画布只在初始化时分配一次 PSRAM，LCD 传输继续用内部 DMA 条带。 |
| [设备层](<main/device/>) | 屏幕、触摸、背光和方向；后台读取 AXP2101、保存 NVS，UI 只取缓存或投递请求。 |

在 [UI 源码清单](<main/ui/sources.cmake>)登记新增页面和控件；其他可移植源码登记在[共享源码清单](<main/sources.cmake>)。固件、桌面预览与主机测试共用这些源码，板级驱动仍只由固件构建。鲸娘沿用[原始 MIT 许可](<WHALE-LICENSE.txt>)；字体许可见 [FONT-LICENSE.txt](<FONT-LICENSE.txt>)。

### 新增主页卡片

1. **做控件**：在 [卡片控件目录](<main/ui/widgets/>) 写卡片，复用现有面板、字体或圆环；单个主页槽位是 **108×56 逻辑像素**。在[共享 UI 源码清单](<main/ui/sources.cmake>) 登记新增的 `.c` 文件。
2. **接入主页和设置**：在[卡片 ID 枚举](<main/device/device.h#L17-L22>)末尾追加 ID，在[卡片设置](<main/ui/pages/settings.c#L21-L34>)补名称、描述和顺序，在[主页](<main/ui/pages/home.c#L218-L227>)创建控件。有卡内翻页，再接入[主页手势分发](<main/ui/pages/home.c#L77-L82>)，避免滑卡片时误切页面。
3. **接数据**：优先复用现有模型；需要新数据时，再接入[主机采集](<host/README.md>)、[桥接协议](<main/bridge/>)和[状态模型](<main/model/>)，明确未配置、缺测、过期时怎么显示。
4. **验证**：先用桌面预览确认布局，用[主机 UI 测试](<tests/ui_host/CMakeLists.txt>)覆盖槽位、交互和缺测状态，再编译固件、到真机验证。新增协议时也补[协议解析测试](<tests/test_bridge_protocol.c>)。

主页仍有 **3 个槽位**；[NVS 存档](<main/device/prefs_nvs.c#L19-L22>)为每个卡片 ID 留了 **3 位**，当前格式最多支持 **8 种卡**。不要重排旧 ID；新增第 9 种前，需要先规划存档迁移。

### 鲸娘动画怎么播放

- **离线选编码。** 电脑把原 PNG 转成 69×66 调色板索引。每个动作从 RLE 完整帧开始；后续只在补丁更小时，记录同行里变了哪些像素。最多连续 3 张补丁。新素材含原版 **22 个动作、268 个播放步骤**；工位沿用原有状态和手势映射，电脑温度只在空闲小动作中使用 Drag 和 Swim。
- **在同一块索引缓冲上更新。** ESP32 按原时序选目标帧。顺播补丁只改变化的索引；跳帧时从最近的完整帧恢复，最多补 3 步，中间帧不上屏。最后只绘制目标帧，仍沿用 PSRAM 画布和整块 LVGL 重绘；本次没有改局部刷屏。
- **可重新导入。** 如有 WGA1 格式的鲸娘素材包，可运行 `python tools/gen_whale_assets.py --pack "<whale-girl-22.wga>"` 导入。常规固件和预览构建直接用已生成的 C 表，不需要这个外部归档。

## 友情链接
鲸娘来源：https://github.com/ccch1mneyyy/dsh-TUI

UI灵感来源：https://github.com/bruc3van/agent-buddy-esp32

## 未来方向

- [连续空闲 30 分钟自动关机](<docs/auto-power-off.md>)（设计提案，尚未实现）。
- 开发更多的使用功能，作为实际工作中的真实有效的工位助手。

## 许可

本项目原创代码和文档采用 [MIT 许可证](<LICENSE>)。第三方素材保留各自的许可：[鲸娘动画](<WHALE-LICENSE.txt>)、[Octicons 图标](<OCTICONS-LICENSE.txt>)、[Unifont 字体](<FONT-LICENSE.txt>)。
