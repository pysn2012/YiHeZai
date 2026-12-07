# YiHezai（易盒崽）板卡

ESP32-S3 双眼桌面机器人：双 GC9A01 240×240 圆屏作眼睛，ES8311/ES7210 音频
（含 AEC），UART 对接舵机/轮式从机板，通过 MCP 工具暴露机器人控制与状态查询。

本板卡是仓库里**唯一**的板卡实现，产品总览与构建入口见仓库根目录
[`README_zh.md`](../../../../README_zh.md)。

## 对外能力（MCP 工具）

| 工具 | 说明 |
| --- | --- |
| `self.robot.basic_control` | 控制底盘持续动作：`forward` / `backward` / `turn_left` / `turn_right` / `stop` |
| `self.robot.get_message` | 按需回读从机状态（`status` / `error` / `voltage` / `temperature` / `servo` / `speed` / `battery`，`all` 取全部） |
| `self.display.revive` | 单眼或双眼变黑时重发面板初始化序列并整屏重绘，无需重启设备 |

串口帧协议（`AA 55` 头、命令码、18 字节状态帧、WiFi 信息帧）以
[`robot_driver.h`](robot_driver.h) 的文件头注释为准。

## 目录结构

| 路径 | 说明 |
| --- | --- |
| `config.h` | 板级引脚/外设配置（串口、I2S、I2C、双屏 SPI、背光、调试开关） |
| `YiHezai.cc` | 板级初始化（I2C/SPI/双屏/按键/MCP 工具/UART）与 `DECLARE_BOARD` 注册 |
| `yihezai_eye_display.*` | 主屏（右眼）：复用 `SpiLcdDisplay` 框架，两阶段显示（见下），并把状态/提示语镜像给副屏 |
| `secondary_display.*` | 副屏（左眼）：`lvgl_port_add_disp` 挂第二块屏，两阶段显示（见下） |
| `eye_gif.*` | 眼睛动画播放器：PSRAM 双画布 + RLE 解码 + 行级脏刷新 |
| `sync_flush.*` | 双屏共享 SPI2 的同步 flush 封装：接管 esp_lcd 完成回调，DMA 完成后才放行 LVGL，消除两屏总线事务交错导致的 `spi_hal_setup_trans` assert |
| `robot_driver.*` | 舵机板 UART 驱动：AA 55 帧协议收发与状态缓存（协议见其头文件注释） |
| `assets/*.rle` | 固件嵌入的眼睛动画（CMake `EMBED_FILES`，仅此类文件参与构建） |
| `assets/emotions/*.rle` | 21 组情绪眼动画（42 个文件，约 1.6MB）：打进 assets 分区而非 app 分区（见下） |
| `tools/` | 素材转换脚本 `gif_to_rgb565.py` 与源 GIF |

## 双眼动画素材管线

源 GIF 不直接进固件，由 PC 端离线预解码（省掉运行时 LZW 解码与全屏颜色转换，
这是帧率瓶颈所在）：

```sh
python tools/gif_to_rgb565.py tools/left_eye_blink.gif  assets/left_eye.rle
python tools/gif_to_rgb565.py tools/right_eye_look.gif  assets/right_eye.rle
```

`.rle` 文件格式与转换细节见 `tools/gif_to_rgb565.py` 文件头注释。

### 情绪眼动画（assets 分区）

待命后的情绪动画不走 `EMBED_FILES`——42 个文件（21 组左右眼）约 1.6MB，app 分区放不下
（构建后仅剩 ~800KB），改打包进 **assets 分区**（8MB，原用 3.6MB）：

```sh
# 批量转换 tools/ 下的情绪 GIF（<情绪>_left.gif / <情绪>_right.gif）
for f in tools/*_left.gif tools/*_right.gif; do
    python tools/gif_to_rgb565.py "$f" "assets/emotions/$(basename "$f" .gif).rle"
done
```

- 接入点：`main/CMakeLists.txt` yihezai 板分支的 `DEFAULT_ASSETS_EXTRA_FILES`，
  经 `build_default_assets.py --extra_files` 打进 `generated_assets.bin` 随固件烧录。
- 运行时：`YiHezaiEyeDisplay::ApplyEmotionEyes` 用 `Assets::GetAssetData` 按文件名
  （`<情绪>_right.rle` / `_left.rle`）取 mmap flash 指针喂给 `EyeGif::Build`，
  左右眼各自独立实例、共用时间线保持同步。
- 文件名即情绪名（与小智服务器 LLM 的标准情绪词表一致：happy/laughing/angry/
  thinking 等 21 个）。**新增情绪只需丢一对 GIF 进 `tools/` 转换**，无需改代码。
- 回退策略：未收录的情绪（`robot_2`/`gear`/`cloud_off` 等本地词）回退 `neutral`；
  情绪素材整体缺失（未打包、或被服务器 OTA 资产更新覆盖掉 assets 分区）时保持
  当前动画不变，内置默认眼仍可正常播放（`EMBED_FILES` 与 assets 分区互为兜底）。

## 两阶段显示（启动期小智原生 UI → 待命后双目 GIF）

启动/配网/激活期间双眼**不显示**眼睛 GIF，改为小智原生 UI，保证配网提示
（热点+网址）、激活提示、OTA 进度对用户可见：

1. **阶段一（开机 → 首次待命）**：主屏保留完整小智 chrome（状态栏/字幕/表情，
   与上游行为一致）；副屏镜像主屏的状态文本与提示语（顶部/底部两个 label，
   主屏 `SetStatus`/`SetChatMessage` 转发推送）。
2. **阶段二（首次进入待命，永久）**：主屏 `SetStatus` 首次收到 `"待命"`
   （= 状态机进入 Idle、开启唤醒词检测，与 `EnableWakeWordDetection(true)` 同刻）
   时一次性闩锁切换——隐藏全部 chrome、双眼铺眼睛动画，并带动副屏同步切换。
   此后 `SetStatus`/`SetChatMessage`/`ShowNotification` 一律吞掉，`SetEmotion`
   按情绪切换双眼动画（见「情绪眼动画」）；断网/告警不回退 UI（错误信息看串口日志）。

边界行为：激活彻底失败（检查新版本重试耗尽）不进待命，设备停留在阶段一，
错误信息持续可见。信号依据：全固件仅状态机 Idle 分支与 `DismissAlert` 两处
发 `STANDBY`，后者也要求已处于 Idle。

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
   消除双眼 timer 相位错开。帧推进按绝对到期时刻 `due_` 判断：回调迟到时
   按素材延时表有界追帧（单次最多 4 帧，超限重锚定），RLE 帧随机访问故只
   解码最终目标帧——迟到表现为跳帧而非慢动作，动画时序始终准确。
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
