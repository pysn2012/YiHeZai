# YiHezai（易盒崽）板卡

ESP32-S3 双眼桌面机器人：双 GC9A01 240×240 圆屏作眼睛，ES8311/ES7210 音频
（含 AEC），UART 对接舵机/轮式从机板，通过 MCP 工具暴露机器人控制与状态查询。

本板卡是仓库里**唯一**的板卡实现，产品总览与构建入口见仓库根目录
[`README_zh.md`](../../../../README_zh.md)。

## 对外能力（MCP 工具）

| 工具 | 说明 |
| --- | --- |
| `self.robot.basic_control` | 控制底盘持续动作：`forward` / `backward` / `turn_left` / `turn_right` / `stop`；转向时眼睛看向要转的那一侧（见「表情怎么被触发」） |
| `self.robot.get_message` | 按需回读从机状态（`status` / `error` / `voltage` / `temperature` / `servo` / `speed` / `battery`，`all` 取全部） |
| `self.eyes.set_expression` | 让眼睛显示指定表情。`expression` 为 21 个情绪名之一（neutral / happy / laughing / sad / angry / crying / surprised / shocked / thinking / confused / embarrassed / kissy / loving / winking / silly / funny / cool / confident / relaxed / sleepy / delicious），`duration_ms` 为保持的毫秒数（默认 5000，范围 500–60000），到时自动恢复（见「表情怎么被触发」） |
| `self.display.revive` | 单眼或双眼变黑时重发面板初始化序列并整屏重绘，无需重启设备 |

串口帧协议（`AA 55` 头、命令码、18 字节状态帧、WiFi 信息帧）以
[`robot_driver.h`](robot_driver.h) 的文件头注释为准。

## 目录结构

| 路径 | 说明 |
| --- | --- |
| `config.h` | 板级引脚/外设配置（串口、I2S、I2C、双屏 SPI、背光、调试开关） |
| `YiHezai.cc` | 板级初始化（I2C/SPI/双屏/按键/MCP 工具/UART）与 `DECLARE_BOARD` 注册 |
| `yihezai_eye_display.*` | 主屏（观众视角右眼）：复用 `SpiLcdDisplay` 框架，开机即进入眼模式（见下），按情绪切换双眼动画；系统通知走眼模式通知条 |
| `secondary_display.*` | 副屏（观众视角左眼）：`lvgl_port_add_disp` 挂第二块屏，播放左眼动画（素材由主屏转发） |
| `eye_gif.*` | 眼睛动画播放器：PSRAM 双画布 + RLE 解码 + 行级脏刷新 |
| `eye_expression.h` | 表情选择：根据下发的情绪、临时表情、对话状态和转向眼神决定该显示哪个表情（纯逻辑，可在主机上单元测试） |
| `sync_flush.h` / `sync_flush.cc` | 双屏共享 SPI2 的同步 flush 封装：接管 esp_lcd 完成回调，DMA 完成后才放行 LVGL，消除两屏总线事务交错导致的 `spi_hal_setup_trans` assert |
| `robot_driver.*` | 舵机板 UART 驱动：AA 55 帧协议收发与状态缓存（协议见其头文件注释） |
| `assets/right_eye.rle` | 开机默认眼（neutral），CMake `EMBED_FILES` 嵌入 app 分区 |
| `assets/emotions/*.rle` | 21 种情绪和 3 个状态表情（聆听中、看向左/右）的眼动画（39 个文件，约 0.63MB）：打进 assets 分区而非 app 分区（见下） |
| `tools/` | 表情生成器 `gen_eyes.py`、转换脚本 `gif_to_rgb565.py`、源 GIF 与预览图 `preview_all.png` |

## 双眼动画素材管线

眼睛动画全部由 `tools/gen_eyes.py` 参数化生成：按眼皮开合、倾斜、视线、瞳孔形状和
配件（怒气记号、泪、汗、腮红、Z、爱心）逐帧渲染单眼画面，导出 GIF，再调用
`gif_to_rgb565.py` 转成固件直读的 `.rle`。源 GIF 不直接进固件，由 PC 端离线预解码
（省掉运行时 LZW 解码与全屏颜色转换，这是帧率瓶颈所在）。依赖 Pillow。

```sh
python tools/gen_eyes.py              # 重新生成全部素材：GIF 写到 tools/，.rle 写到 assets/
python tools/gen_eyes.py --keyframes  # 另外输出每种情绪全部不同画面的预览图
```

- 命名按**观众视角**的左右（正对机器人站着时的左右，不是机器人自身的左右）：
  `<情绪>_right.rle` 是主屏素材，对应观众视角右边那只眼，内侧在画面左侧；
  `<情绪>_left.rle` 是副屏素材，对应观众视角左边那只眼，内侧在画面右侧。左右眼画面
  不同的情绪（眼皮倾斜、腮红、泪、汗等有内外侧含义）才有 `_left`，由生成器比较两眼
  画面后自动决定是否输出。（v0.2、v0.3 按"机器人自身的左右"来画，真机上两眼内侧画反，
  v0.4 改正。）
- 两只眼分别渲染而不是整图翻转：有内外侧含义的量镜像，视线、星光和高光位置两眼一致。
- REYE 是 RGB565 游程编码，体积只取决于色块边缘数：素材全部是平涂色块加抗锯齿，
  内容相同的帧共用一份数据，21 种情绪合计约 0.6MB。
- `assets/right_eye.rle`（开机默认眼）就是 neutral 的主屏素材，由同一次生成写出。

`.rle` 文件格式与转换细节见 `tools/gif_to_rgb565.py` 文件头注释。

### 情绪眼动画（assets 分区）

情绪动画不走 `EMBED_FILES`，打进 **assets 分区**（8MB）：

- 接入点：`main/CMakeLists.txt` yihezai 板分支的 `DEFAULT_ASSETS_EXTRA_FILES`，
  经 `build_default_assets.py --extra_files` 打进 `generated_assets.bin` 随固件烧录。
- 运行时：`YiHezaiEyeDisplay::ApplyEmotionEyes` 用 `Assets::GetAssetData` 按文件名
  取 mmap flash 指针喂给 `EyeGif::Build`：主屏用 `<情绪>_right.rle`，副屏优先用
  `<情绪>_left.rle`，没有则与主屏共用。左右眼各自独立实例、共用时间线保持同步；
  切换前调 `EyeGif::RebaseTimeline()`，新动画从第 0 帧播起。
- 文件名即情绪名（与小智服务器 LLM 的标准情绪词表一致：happy/laughing/angry/
  thinking 等 21 个）。新增或调整表情：改 `gen_eyes.py` 里的情绪定义后重新生成，无需改代码。
- 回退策略：未收录的情绪（`robot_2`/`gear`/`cloud_off` 等本地词）回退 `neutral`；
  情绪素材整体缺失（未打包、或被服务器 OTA 资产更新覆盖掉 assets 分区）时保持
  当前动画不变，内置默认眼仍可正常播放（`EMBED_FILES` 与 assets 分区互为兜底）。

### 表情怎么被触发

该显示哪个表情由 `eye_expression.h` 决定，显示类只负责把结果喂给 `ApplyEmotionEyes`。
同一时刻有多路输入时，按下面的顺序取最靠前的一个：

1. **临时表情**：MCP 工具 `self.eyes.set_expression`（`YiHezai.cc`）调用
   `YiHezaiEyeDisplay::SetExpressionOverride`，立即切到指定表情并保持 `duration_ms` 毫秒。
   生效期间其他输入都不改变画面，到时回到此刻该显示的表情；再点一个表情会替换并重新计时。
   表情名大小写不敏感；拼错时工具返回可用表情清单，画面不变。唤醒应答也走这条通道。
2. **眼神跟随**：`basic_control` 执行 `turn_left` / `turn_right` 后，眼睛看向机器人要转的
   那一侧（`SetMotionGaze`，方向与动作名一致：`look_left` = 机器人自己的左侧），收到 `stop`、
   前进后退或 10 秒内没有后续命令时回正。`basic_control` 只发一帧串口命令，固件不知道动作
   何时结束，所以只能按命令触发加超时。
3. **聆听中**：设备在听用户说话时（状态机下发"聆听中"）显示 `listening`——睁大眼睛专注地
   看着对方。说话、待命时不起作用。
4. **下发的情绪**：大模型回复时下发情绪词，`SetEmotion` 收到后切换双眼；状态机每次切换
   状态会重发 `neutral`。没有情绪时显示 `neutral`。

**唤醒应答**：状态机进入"连接中"（被叫醒、按键或手动开始聆听）时，眼睛先愣一下
（`surprised`，0.5 秒）再进入聆听；如果此时正有点的表情在显示，则不抢它的画面。

**新增或改名表情**：改 `tools/gen_eyes.py` 的表情表并重新生成素材，同时修改 `YiHezai.cc`
里的 `kExpressionHelp`（工具描述和出错提示用的清单）；状态表情的名字要与 `eye_expression.h`
一致。

## 开机即眼（眼模式）

双眼从上电起就是眼睛动画，没有小智原生 UI 阶段（原"首次待命才切眼"的两阶段设计
已废弃）：

1. **进入**：主屏 `SetupUI` 先构建完整小智 chrome（保证框架对象有效），随即隐藏全部
   chrome、一次性闩锁进入眼模式，并带动副屏一起铺上开机默认眼。
2. **之后** `SetStatus`/`SetChatMessage`/`ShowNotification` 不再显示普通状态字与对话
   字幕（串口日志可查）；`SetEmotion` 按情绪切换双眼动画，"连接中/聆听中"两个状态会
   联动表情（见「表情怎么被触发」）；断网/告警不回退到 UI。
3. **必须人看的系统信息**（激活码、配网热点+网址、OTA 进度）走眼模式通知条
   （`eye_notification_`，挂在 screen 顶层的独立 label，不依赖被隐藏的状态栏）：
   `Application::Alert` 经 `ShowNotification` 显示，按调用方时长显示后自动隐藏，
   回到待命时清除。

## 双屏刷新架构（降低丢回调的调度设计）

两块 GC9A01 共享一条 SPI2 总线，由 esp_lvgl_port 的**单个** `taskLVGL`
（优先级 2、钉核 1，压在语音任务之下）轮流刷新。此模型下帧节拍的可靠性
依赖三个设计：

1. **系统 tick 1000Hz**（config.json `sdkconfig_append` 注入
   `CONFIG_FREERTOS_HZ=1000`）：LVGL 任务循环每轮结尾有无条件 `vTaskDelay(1)`，
   100Hz 时 1 tick=10ms，与帧节拍同量级零余量，任何延迟都会让节拍翻倍；
   1000Hz 后余量为节拍的 10 倍以上。
2. **单共享帧定时器 + 墙钟调度**（`eye_gif.cc`）：全部 `EyeGif` 实例注册到
   类内静态注册表，共用一个 20ms `lv_timer`（帧间隔下限 80ms，见 config.h
   `EYE_GIF_MIN_FRAME_INTERVAL_MS`，即帧率上限约 12.5fps，削减解码/刷屏开销），
   同一轮 handler 内依次推进，
   消除双眼 timer 相位错开。帧推进按公共时间线：全部实例共用一个原点
   （`s_timeline_t0`），每轮用墙钟对时间线取模直接定位目标帧，两眼同一墙钟必得
   同一相位；RLE 帧随机访问，只解码最终目标帧——回调迟到表现为跳帧而非慢动作，
   动画时序始终准确。
3. **UART 接收任务降压**（`robot_driver.cc`）：优先级 10→5（低于语音链路）、
   钉核 0（与 WiFi 同核，避开 LVGL 所在核 1），周期状态帧日志降为 LOGD，
   消除周期性抢占抖动源。

## 调试开关

`config.h` 中 `EYE_GIF_DEBUG_OVERLAY`：置 1 后双眼屏顶部显示 `N fps | 情绪`
调试覆盖层，置 0 关闭（正式固件默认）。
`EYE_GIF_MIN_FRAME_INTERVAL_MS` 为帧间隔下限（帧率上限，默认 80ms≈12.5fps）。

## 构建

先激活 ESP-IDF v6.0.2 环境，再在**仓库根目录**执行（`build.py` 的板卡参数是相对
`main/boards/` 的路径，即 `qlb/yihezai`）：

```sh
python scripts/build.py qlb/yihezai --name yihezai
```

Windows 下可直接用仓库根目录的 `build.cmd`（自动激活 ESP-IDF 6.0.2）：`build.cmd` 增量构建，
`build.cmd flash COMx` 构建 + 烧录，`build.cmd fc COMx` 再加串口监视器；环境要求见根目录 README。

只想验证显示链路时打开 `CONFIG_DISPLAY_ONLY_TEST`（跳过音频、网络、MCP、按键、UART）。
注意 `build.py` 每次都会重新生成 `sdkconfig`：临时试验用 `idf.py menuconfig` 改完后直接
`idf.py build`，不要经由 `build.cmd` / `build.py`。

## 已知问题

- 偶发死机 / 卡死：已定位并修复三类原因（2026-12-02 提交）——
  1. 服务端断连而 WiFi 仍连着时，会话会永远停在聆听 / 说话，纯语音用户无法自救：
     `application.cc` 的会话看门狗每 10s 检查一次，超时即关闭会话回到待命。
  2. DMA 完成事件真丢时，LVGL 任务持锁阻塞约 30s 后才由 `DisplayLockGuard` 在别的任务里
     abort，且日志指向错误位置：改为下条的两级超时。
  3. NVS 读写失败会触发开机重启循环：现在只记日志。

  真机定性验证通过，但没有长时间的定量基线，不能视为根除；复位原因
  （`LogResetReason()`）与 30s 堆水位（`StartHealthMonitor()`）日志保留，用来确认
  是否还有未覆盖的情形。
- 双屏共享 SPI2 偶发丢回调：**根因未定位**，为什么会丢没有答案。缓解措施不变
  （`sync_flush` 同步刷新 + 1000Hz tick）。改变的是丢事件之后的后果——`sync_flush` 的等待
  分两级（`sync_flush.h`：100ms / 2000ms）：超过 100ms 只告警并继续等，迟到的完成事件由
  本块自己消费，两屏事务不再重新交错；累计 2s 仍无完成事件则判定丢失，直接
  `esp_system_abort`——不再冻结约 28s，复位日志落在真正的故障点。每 10s 打印
  `diag[屏名]: flushes / timeouts / late` 计数，丢回调的频率首次可测量。下一步是长时间
  运行，看 `timeouts` 与什么事件相关（例如 flash 擦写期间中断被推迟），尚未进行。
