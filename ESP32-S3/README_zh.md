# 易盒崽（YiHezai）

（中文 | [English](README.md)）

> 基于开源项目 [小智 AI（xiaozhi-esp32）](https://github.com/78/xiaozhi-esp32) 的 ESP32-S3 双眼桌面机器人固件。
> 本仓库是**易盒崽单一板卡**的产品固件，只包含 `main/boards/qlb/yihezai/` 一块板级实现。

一句话概括：两块 1.28 寸 GC9A01 圆屏当眼睛（21 组情绪动画），ES8311 + ES7210 双麦克风音频带 AEC，
UART 连下层舵机/轮式从机板，大模型通过 MCP 工具即可让机器人做动作、读状态。

## 功能

- **双目情绪动画**：21 组情绪 GIF 在 PC 端离线转成 RLE，打进 8MB assets 分区；
  待命后由眼睛动画播放器接管双眼，左右眼共用一个帧定时器保持同步。
- **两阶段显示**：开机 → 首次待命的配网 / 激活阶段保留小智原生 UI（配网提示、激活码、进度），
  首次进入待命后一次性切换到眼睛动画；此后状态与提示语不再占用屏幕。
- **语音**：离线唤醒用 ESP-SR MultiNet7 自定义唤醒词「易盒崽」（`yi he zai`），双麦克风按声音
  强度选路、静音期重同步、唤醒支路自动增益；Opus 音频流，对话走小智的流式 ASR / LLM / TTS。
- **音频前端**：ES8311（DAC）+ ES7210（ADC）@ 24 kHz。待机时用单麦识别前端做唤醒（AEC 常开），
  按“高出自身底噪最多”选用一路麦克风（96 ms 防抖，碰触噪声不会来回切），只插一个麦克风或一路被遮住也能唤醒；
  对话期锁定唤醒时选中的那一路，切到全双工 AEC，可以边播边听。
  功放 NS4150B 由硬件上拉常使能。
- **机器人从机**：UART1 @115200 8N1，`AA 55` 自定义帧协议（命令帧 / 状态帧 / WiFi 信息帧），
  支持前进、后退、左转、右转、停止，以及电压、板温、四路舵机角度、左右轮转速、电量的状态回读。
- **MCP 工具**（设备端）：

  | 工具 | 作用 |
  | --- | --- |
  | `self.robot.basic_control` | 控制底盘持续动作：forward / backward / turn_left / turn_right / stop |
  | `self.robot.get_message` | 按需回读从机状态字段（status / error / voltage / temperature / servo / speed / battery） |
  | `self.display.revive` | 单眼或双眼变黑时重发面板初始化并整屏重绘，无需重启 |

- **显示自愈**：每 10 s 向双眼重发 `DISPON`，挡杂散关屏命令；面板复位场景用 `self.display.revive` 恢复。
- **通信与配网**：WebSocket 与 MQTT + UDP 两种小智协议；BOOT 键进入热点配网
  （默认配置未启用蓝牙，不支持 BluFi）；已存网络连不上而进入配网后，每 180 s 自动退出热点重试一次。
- **健壮性**：会话看门狗（聆听 / 说话时长时间收不到下行主动结束会话）；NVS 读写失败只记日志，
  不再触发开机重启循环；开机打印复位原因（看门狗 / panic / 欠压 / 上电），每 30 s 打印堆水位，便于事后取证。
- **在线升级 / 资产下载默认关闭**：由 Kconfig 总开关控制（`ENABLE_ONLINE_FIRMWARE_UPGRADE` /
  `ENABLE_ONLINE_ASSETS_DOWNLOAD`），因为当前实现没有签名校验，且原地擦写没有备份分区。

## 硬件

| 项目 | 配置 |
| --- | --- |
| 主控 | ESP32-S3，16MB Flash + 8MB PSRAM |
| 显示 | 2 × GC9A01 240×240 圆屏，共享 SPI2 总线，仅 CS 不同 |
| 显示引脚 | MOSI 11 / CLK 12 / DC 17 / RST 18（双屏共享）；CS 10（右眼）/ CS 9（左眼）；背光 38 |
| 音频 | ES8311（DAC）+ ES7210（ADC），24 kHz 采样，双麦克风输入（MIC1 + MIC2），ES7210 参考通道做 AEC |
| 音频引脚 | I2S MCLK 16 / BCLK 6 / WS 3 / DOUT 1 / DIN 15；I2C SDA 7 / SCL 8 |
| 按键 | BOOT（GPIO0）：启动期进配网，运行期切换对话 |
| 机器人从机 | UART1，TX GPIO4 / RX GPIO5，115200 8N1 |
| 分区表 | `partitions/v2/16m.csv`：两个 3.94MB app 分区（ota_0 / ota_1）+ 8MB assets 分区 |

引脚定义见 `main/boards/qlb/yihezai/config.h`。

## 快速开始

### 环境要求

- **ESP-IDF v6.0.2**（必须）：`main/idf_component.yml` 的组件版本按 6.0.2 锁定；
  6.1.1 实测唤醒失效（启动期内部 RAM 枯竭），已回退。
- **Windows**：`build.cmd` 是 cmd 批处理，是本仓库唯一验证过的构建入口。它自动激活 ESP-IDF 6.0.2，
  默认探测 `C:\Espressif\frameworks\esp-idf-v6.0.2`、`%USERPROFILE%\.espressif\frameworks\esp-idf-v6.0.2`
  等标准安装位置；装在别处时先设置环境变量 `YIHEZAI_IDF_PATH`。
- **联网**：首次构建由组件管理器下载约 520MB 依赖到 `managed_components/`。
- **纯 ASCII 路径**：仓库不要放在含中文的路径下，否则 cmake 在配置阶段崩溃；
  Windows 用户名含中文时，ESP-IDF 工具目录也要装到 ASCII 路径。
- 构建脚本只依赖 Python 标准库，不需要额外 pip 安装。

### 一键构建（Windows）

在仓库根目录执行，串口号换成实际的：

| 命令 | 作用 |
| --- | --- |
| `build.cmd` | 增量构建，产物在 `build/`（`YiHeZai.bin` 与整机镜像 `merged-binary.bin`） |
| `build.cmd clean` | 删除 `build/` 后全量重建 |
| `build.cmd flash COM16` | 构建 + 烧录（含 assets 分区） |
| `build.cmd fc COM16` | 构建 + 烧录 + 打开串口监视器 |
| `build.cmd monitor COM16` | 只打开串口监视器 |

串口也可以用环境变量 `COM` 指定（默认 COM3），位置参数优先。

### 手动构建（其他系统，未验证）

```sh
source $IDF_PATH/export.sh                            # ESP-IDF v6.0.2
python3 scripts/build.py qlb/yihezai --name yihezai   # 选板卡并注入该板卡的 sdkconfig_append
idf.py -p /dev/ttyUSB0 flash monitor                  # 串口号换成实际的
```

### 注意事项

- `build.cmd` / `build.py` 每次都会从 `sdkconfig.defaults` + 板级 `config.json` 的 `sdkconfig_append`
  重新生成 `sdkconfig`，menuconfig 里手改的值不会保留。要长期生效，改
  `main/boards/qlb/yihezai/config.json` 的 `sdkconfig_append` 或 `main/Kconfig.projbuild` 的默认值。
- 改过唤醒词 / 分区表 / 菜单配置后**必须重新 build + flash**，否则设备仍跑旧配置。
- 改过分区表布局时先 `idf.py erase-flash` 再烧录，避免旧数据错位。
- 只想验证显示链路时，可打开 `CONFIG_DISPLAY_ONLY_TEST`（跳过音频、网络、MCP、按键、UART）。
- 唤醒词相关配置都在 `main/Kconfig.projbuild` 的 `CONFIG_CUSTOM_WAKE_WORD*`（唤醒词、阈值、解码窗口、
  双麦、AGC），本板的取值由 `main/boards/qlb/yihezai/config.json` 注入；打开 `CONFIG_CUSTOM_WAKE_WORD_DIAG`
  和 `CONFIG_AUDIO_INPUT_LEVEL_DIAG` 后每 10 s 打印一次诊断日志。

## 目录结构

| 路径 | 说明 |
| --- | --- |
| `main/boards/qlb/yihezai/` | 唯一的板级实现：双屏、眼睛动画、同步刷新、舵机板 UART、MCP 工具；`config.h` 引脚定义，`config.json` 构建注入项 |
| `main/application.*` | 主事件循环、协议生命周期、状态机调度、会话看门狗 |
| `main/protocols/` | 传输无关协议层 + WebSocket / MQTT+UDP 实现 |
| `main/audio/` | 编解码器、音频任务、AFE 前端（双麦 / AEC）、MultiNet 自定义唤醒词 |
| `main/display/`、`main/led/` | 可复用的显示实现与 LED 接口 |
| `main/mcp_server.*` | 设备端 MCP 工具注册与分发 |
| `main/Kconfig.projbuild` | 全部构建配置项：板卡、唤醒词阈值 / 解码窗口、AEC 模式、诊断开关、在线升级总开关 |
| `main/idf_component.yml` | 组件清单，版本用 `==` 钉死 |
| `partitions/` | 分区表，本板用 `v2/16m.csv` |
| `scripts/` | 构建入口（`build.py`）、资产打包（`build_default_assets.py`）、语言表生成（`gen_lang.py`）、素材转换工具 |
| `build.cmd` | Windows 一键构建 / 烧录脚本 |
| `sdkconfig.defaults*` | 配置默认值，`build.py` 读取 |

## 文档

- [板卡说明：YiHezai（易盒崽）](main/boards/qlb/yihezai/README.md) —— MCP 工具、目录结构、动画素材管线、两阶段显示、双屏刷新架构、调试开关
- 机器人 UART 帧协议：帧格式与命令帧 / 状态帧字段以 `main/boards/qlb/yihezai/robot_driver.h` 的文件头注释为准
- 通信协议（WebSocket / MQTT + UDP / MCP）沿用小智的约定，说明见上游仓库 [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)。

## 当前状态与已知问题

- **双屏共享 SPI2 的偶发丢回调**：用同步 flush 封装（DMA 完成回调才放行 LVGL）+ 1000Hz tick 缓解。
  flush 等待是两级超时：超过 100 ms 只告警继续等，累计 2 s 仍无完成事件则判定事件丢失，直接复位，
  日志落在真正的故障点（原先会先冻结约 28 s，且日志指向错误位置）。
- **偶发死机 / 卡死**：2026-12-02 提交的一批修复针对已定位的几类原因——服务端断连导致会话挂死
  （会话看门狗）、sync_flush 完成事件丢失（上面的两级超时）、NVS 读写失败导致开机重启循环。
  真机定性验证通过，尚无长时间的定量基线；复位原因与堆水位日志保留，用于事后取证。
- **唤醒链路**：解码窗口 6 s、阈值 10%、双麦选路 + AGC 是真机调出来的当前取值，没有定量基线；
  每一项都有对应的 Kconfig 开关（`CONFIG_CUSTOM_WAKE_WORD_*`、`CONFIG_CONVERSATION_AEC_FULL_DUPLEX`）
  可以单独回退，改动后需要真机复测。

## 来源与许可

本项目基于 [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)（MIT 许可）二次开发，
修订与新增部分同样以 MIT 许可发布，原始版权声明见 [LICENSE](LICENSE)。
小智官方的板卡矩阵与发布变体文档不适用于本仓库，本仓库只维护易盒崽一块板卡。
