# YiHezai（易盒崽）板卡

ESP32-S3 双眼桌面机器人：双 GC9A01 240×240 圆屏作眼睛，ES8311/ES7210 音频
（含 AEC），UART 对接舵机/轮式从机板，通过 MCP 工具暴露机器人控制与状态查询。

本板卡是仓库里**唯一**的板卡实现，产品总览与构建入口见仓库根目录
[`README_zh.md`](../../../../README_zh.md)。当前社区版固件 v0.7，版本号 `2.4.107`。

## 对外能力（MCP 工具）

| 工具 | 说明 |
| --- | --- |
| `self.robot.basic_control` | 控制底盘持续动作：`forward` / `backward` / `turn_left` / `turn_right` / `stop`；转向时眼睛看向要转的那一侧（见「表情怎么被触发」） |
| `self.robot.get_message` | 按需回读从机状态（`status` / `error` / `voltage` / `temperature` / `servo` / `speed` / `battery`，`all` 取全部） |
| `self.robot.get_pose` | 获取当前姿态与只读姿态联动状态：脖子转动/俯仰、左右手臂相对基线的角度、是否抬起、当前联动眼神、最近一次联动事件、联动是否开启。只读取状态帧，不控制舵机（见「只读姿态联动」） |
| `self.robot.calibrate_pose` | 把当前姿态记为只读姿态联动的基线（脖子居中、手臂自然放下），并清掉当前联动眼神与联动短时表情；只读取状态帧 |
| `self.robot.set_pose_linkage` | 打开或关闭只读姿态联动：`enabled=true/false`。关闭时清掉当前联动眼神与联动短时表情，不动用户临时表情和手动转向眼神（见「只读姿态联动」） |
| `self.eyes.set_character` | 切换眼睛角色。`character` 取 `normal`（正常角色，默认，只显示 10 种普通情绪）或 `sharingan`（写轮眼角色，默认三勾玉写轮眼，表情偏激进，另可点瞳术表情）。切换会清掉正在显示的临时表情并立即按新角色刷新；每次被叫醒会复位为 `normal`（见「表情怎么被触发」） |
| `self.eyes.set_expression` | 让眼睛显示指定表情。`expression`：`normal` 角色用 10 个保留的情绪名（neutral / happy / sad / angry / surprised / thinking / sleepy / loving / winking / cool）；v0.6 精简掉的 11 个旧名（laughing / funny / silly / delicious / crying / shocked / kissy / confident / confused / embarrassed / relaxed）仍接受，并映射到保留的表情（见「两种角色」）；`sharingan` 角色下情绪按写轮眼风格显示，另接受 `furious`（暴怒，与 angry 共用同一个激进表情）和 3 个瞳术表情 `mangekyo`（万花筒写轮眼）、`eternal_mangekyo`（永恒万花筒写轮眼）、`rinnegan`（轮回眼）。`duration_ms` 为保持的毫秒数（默认 5000，范围 500–60000），到时恢复到当前角色此刻该显示的表情（见「表情怎么被触发」） |
| `self.display.revive` | 单眼或双眼变黑时重发面板初始化序列并整屏重绘，无需重启设备 |

串口帧协议（`AA 55` 头、命令码、18 字节状态帧、WiFi 信息帧）以
[`robot_driver.h`](robot_driver.h) 的文件头注释为准。

## 目录结构

| 路径 | 说明 |
| --- | --- |
| `config.h` | 板级引脚/外设配置（串口、I2S、I2C、双屏 SPI、背光、调试开关） |
| `YiHezai.cc` | 板级初始化（I2C/SPI/双屏/按键/MCP 工具/UART/只读姿态联动任务）与 `DECLARE_BOARD` 注册 |
| `yihezai_eye_display.*` | 主屏（观众视角右眼）：复用 `SpiLcdDisplay` 框架，开机即进入眼模式（见下），按角色/情绪/状态切换双眼动画；系统通知走眼模式通知条 |
| `secondary_display.*` | 副屏（观众视角左眼）：`lvgl_port_add_disp` 挂第二块屏，播放左眼动画（素材由主屏转发） |
| `eye_gif.*` | 眼睛动画播放器：PSRAM 双画布 + RLE 解码 + 行级脏刷新 |
| `eye_expression.h` | 表情选择：根据当前角色、下发的情绪、临时表情、对话状态、转向眼神和姿态联动决定该显示哪个表情素材（纯逻辑，可在主机上单元测试） |
| `servo_linkage.h` | 只读姿态联动纯逻辑状态机：从状态帧的舵机角度/状态/电量推导眼神、短时表情和提示音（基线相对角度、去抖滞回、挥手/举手/双臂举起、故障/低电锁存；不依赖 ESP-IDF，可在主机上单元测试） |
| `sync_flush.h` / `sync_flush.cc` | 双屏共享 SPI2 的同步 flush 封装：接管 esp_lcd 完成回调，DMA 完成后才放行 LVGL，消除两屏总线事务交错导致的 `spi_hal_setup_trans` assert |
| `robot_driver.*` | 舵机板 UART 驱动：AA 55 帧协议收发与状态缓存（协议见其头文件注释） |
| `assets/right_eye.rle` | 开机默认眼（neutral），CMake `EMBED_FILES` 嵌入 app 分区 |
| `assets/emotions/*.rle` | 正常角色保留的 10 种情绪（含 6 个左眼素材）、3 个状态表情（聆听中、看向左/右）与写轮眼角色的 8 个素材（三勾玉写轮眼、万花筒写轮眼、永恒万花筒写轮眼、轮回眼，加 `sharingan_happy` / `sharingan_angry` / `sharingan_look_left` / `sharingan_look_right`，其中 `sharingan_angry` 另有左眼素材），共 28 个文件，约 1.55MB（1,552,486 字节）：打进 assets 分区而非 app 分区（见下） |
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
- 两只眼分别渲染而不是整图翻转：有内外侧含义的量（眼皮倾斜、配件位置）镜像，视线、
  星光和高光位置两眼一致。眼皮倾斜按带符号的横向位置计算，左右眼互为镜像（外眼角高、
  内眼角低）——v0.6 修正了早期版本用 `abs(x)` 丢掉符号、导致左眼拱起/右眼凹陷（写轮眼
  愤怒看起来"一只三角朝上、一只朝下"）的问题。
- REYE 是 RGB565 游程编码，体积只取决于色块边缘数：素材全部是平涂色块加抗锯齿，
  内容相同的帧共用一份数据，正常角色保留的 10 种情绪（16 个文件）、3 个状态表情和写轮眼
  角色 8 个素材（9 个文件）合计 28 个文件、1,552,486 字节（约 1.55MB）。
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
- 文件名即素材名。正常角色保留 10 个情绪素材（+ 6 个左眼素材）；服务端下发的 21 个
  标准情绪词里被精简掉的 11 个在 `eye_expression.h` 里按别名映射到保留的表情（不单独
  出素材）。另有 3 个状态表情 `listening`、`look_left`、`look_right`。

### 两种角色：正常角色与写轮眼角色

`self.eyes.set_character` 切换角色（默认 `normal`）。角色只保存在内存里，每次被叫醒
（进入"连接中"）先把角色复位为 `normal` 再触发唤醒应答，见「表情怎么被触发」。

- **正常角色（normal）**：只保留 10 种情绪素材，`self.eyes.set_expression` 的说明
  也只列这 10 个；被精简掉的 11 个旧情绪词仍接受，按别名映射到保留的表情；瞳术名、
  `furious`、`sharingan_*` 内部素材名和状态表情名一律拒绝。

  | 保留的表情（10） | 旧词映射到它（11 个旧词） |
  | --- | --- |
  | `neutral` | `embarrassed`、`relaxed` |
  | `happy` | `laughing`、`funny`、`silly`、`delicious` |
  | `sad` | `crying` |
  | `angry` | — |
  | `surprised` | `shocked` |
  | `thinking` | `confused` |
  | `sleepy` | — |
  | `loving` | `kissy` |
  | `winking` | — |
  | `cool` | `confident` |

- **写轮眼角色（sharingan）**：以三勾玉写轮眼 `sharingan_3tomoe` 为默认表情（聆听中
  也复用它），情绪只做两组映射，其余全部回退三勾玉：
  - `happy` / `laughing` / `funny` / `silly` / `winking` / `delicious` → `sharingan_happy`
    （眯眼冷笑，三勾玉仍可见并旋转）
  - `angry` / `furious` → `sharingan_angry`（压低的窄眼配强烈上挑倾斜、轻微抖动；
    左右眼倾斜互为镜像，有 `_right` 和 `_left` 两份素材）
  - 转向眼神 → `sharingan_look_left` / `sharingan_look_right`（视线大幅偏过去并停住，
    静止单帧）
  - 其余标准情绪（neutral / surprised / shocked / sad / crying / thinking / confused /
    relaxed / cool / confident / embarrassed / sleepy / loving / kissy）与未知词 →
    回退 `sharingan_3tomoe`。v0.6 删除了 `sharingan_surprised`（惊讶不再有专属素材）；
    不做伤心、哭、喜欢、困等专属素材，也不加腮红、泪、汗、爱心、Z、怒气之类贴纸，
    只做眼部变化。
- **瞳术表情**（仅写轮眼角色可点名）：`mangekyo`（万花筒写轮眼）、`eternal_mangekyo`
  （永恒万花筒写轮眼）、`rinnegan`（轮回眼）。它们作为临时表情，默认保持 5 秒后自动
  回到写轮眼当前表情；`furious` 在写轮眼角色下也可点名，显示与 angry 相同的
  `sharingan_angry`。
- **图案与旋转**：保留 4 个瞳术素材，按项目所有者提供的 7 张参考图绘制。
  - `sharingan_3tomoe`：红色虹膜配 3 个勾玉、暗红细环和黑色瞳孔；18 帧 × 6.67°
    （覆盖 120° 对称周期，80ms/帧，一圈 1440ms）。
  - `mangekyo`：黑色底上的红色六芒星、波浪黑环和花瓣黑弧；18 帧 × 3.33°
    （60° 周期，一圈 1440ms）。
  - `eternal_mangekyo`：在万花筒上叠三刃黑色手里剑和红色圆心；24 帧 × 5°
    （120° 周期，一圈 1920ms）。
  - `rinnegan`：淡紫灰虹膜 + 细紫灰外缘 + 六重黑色正圆同心环 + 小瞳孔；静止单帧
    （80ms/帧），不旋转、不加任何光效。
  旋转素材的最后一帧再转一步正好回到第一帧，循环无缝；这些素材两眼画面相同，只用
  `_right` 素材；只有 `sharingan_angry` 因眼皮倾斜左右眼不同而另有 `_left`。写轮眼红、
  轮回眼紫等专用色只进写轮眼/瞳术素材的调色板，普通情绪素材不受影响。
- **回退策略**：正常角色未收录的情绪（`robot_2`/`gear`/`cloud_off` 等本地词）回退
  `neutral`；写轮眼角色缺失的写轮眼素材先回退 `sharingan_3tomoe`，再缺回退 `neutral`；
  仍然缺失（未打包、或被服务器 OTA 资产更新覆盖掉 assets 分区）时保持当前动画不变，
  内置默认眼仍可正常播放（`EMBED_FILES` 与 assets 分区互为兜底）。

### 表情怎么被触发

该显示哪个表情由 `eye_expression.h` 决定，显示类只负责把结果喂给 `ApplyEmotionEyes`。
同一时刻有多路输入时，按下面的顺序取最靠前的一个：

1. **临时表情**：MCP 工具 `self.eyes.set_expression`（`YiHezai.cc`）调用
   `YiHezaiEyeDisplay::SetExpressionOverride`，立即切到指定表情并保持 `duration_ms` 毫秒。
   生效期间其他输入都不改变画面，到时回到当前角色此刻该显示的表情；再点一个表情会替换并
   重新计时。表情名大小写不敏感；写轮眼角色的瞳术表情默认保持 5 秒（`duration_ms`
   默认值）。取值按角色校验：正常角色认 21 个标准情绪词（保留的 10 个 + 11 个旧别名，
   旧别名映射到保留的表情）；写轮眼角色认 21 个情绪词（愉悦组 → `sharingan_happy`、
   `angry`/`furious` → `sharingan_angry`，其余回退三勾玉）、`furious` 和三种瞳术表情。
   名字不在当前角色允许范围、对应素材缺失或拼错时工具返回可用表情清单，画面不变。
   切换角色会清掉正在显示的临时表情和它的定时器。唤醒应答也走这条通道。
2. **眼神跟随**：`basic_control` 执行 `turn_left` / `turn_right` 后，眼睛看向机器人要转的
   那一侧（`SetMotionGaze`，方向与动作名一致：`look_left` = 机器人自己的左侧），收到 `stop`、
   前进后退或 10 秒内没有后续命令时回正。正常角色显示 `look_left` / `look_right`，写轮眼
   角色显示 `sharingan_look_left` / `sharingan_look_right`。`basic_control` 只发一帧串口
   命令，固件不知道动作何时结束，所以只能按命令触发加超时。
3. **姿态联动短时表情**：只读姿态联动触发的手势/提醒表情（`SetLinkageReaction`），只接受
   21 个服务端标准情绪词并按当前角色映射素材，保持 2.5–5 秒（见「只读姿态联动」）；低于
   临时表情和手动转向眼神，高于联动眼神、聆听中和下发情绪。
4. **姿态联动眼神**：脖子转动（状态帧 `servo[3]`）偏离基线超过阈值并去抖后带来的持续
   眼神方向（`SetPostureGaze`），无时限，由联动任务在脖子回正、联动关闭或重新校准时清除；
   低于联动短时表情，高于聆听中和下发情绪。手动转向眼神（第 2 项）生效期间被盖住，手动眼神
   结束或临时表情结束时自动回落到这里。
5. **聆听中**：设备在听用户说话时（状态机下发"聆听中"）显示专注看对方的表情：正常角色
   是 `listening`，写轮眼角色复用默认三勾玉 `sharingan_3tomoe`。说话、待命时不起作用。
6. **下发的情绪**：大模型回复时下发情绪词，`SetEmotion` 收到后按当前角色映射并切换双眼；
   状态机每次切换状态会重发 `neutral`。正常角色旧别名按上表映射、未收录的情绪回退
   `neutral`；写轮眼角色按上面两组映射，其余和未知情绪回退 `sharingan_3tomoe`。

**唤醒应答**：状态机进入"连接中"（被叫醒、按键或手动开始聆听）时：

- 当前是写轮眼角色：先把角色复位为 `normal`，清掉正在显示的临时表情（含瞳术）及其定时器，
  再触发唤醒应答——正常角色的 `surprised`（0.5 秒），随后进入正常角色聆听中。
- 当前本来就是正常角色：若此时正有临时表情在显示，则不抢它的画面（保持 v0.4 行为）；
  否则同样先愣一下（`surprised`，0.5 秒）再进入聆听。
- 无论哪个角色，被叫醒时都会清掉姿态联动短时表情（避免唤醒应答 0.5 秒结束后又冒出手势
  表情）；不动用户点的临时表情，联动眼神（脖子方向）仍有效，应答结束、进入聆听后若脖子
  仍偏着则按联动眼神（第 4 项）显示。

**新增或改名表情**：改 `tools/gen_eyes.py` 的表情表（`EXPRESSIONS` 情绪、
`STATE_EXPRESSIONS` 状态表情、`SHARINGAN_STYLES` 写轮眼基础瞳术素材、
`SHARINGAN_EXPRESSIONS` 写轮眼专属表情）并重新生成素材。正常角色保留的 10 个情绪名同时写在
`YiHezai.cc` 的 `kExpressionHelp`（工具描述和出错提示共用，旧别名不列）；状态表情名、
写轮眼素材名、旧别名表和情绪映射在 `eye_expression.h`，增删或改名时两处和工具描述要同步修改。

### 只读姿态联动（v0.7）

用舵机板状态帧里的姿态驱动眼睛和提示音，**只读**：不改 `AA 55` 帧协议、不逆向、不发送任何
动作命令，只沿用现有的 `GET_STATUS` 查询帧。舵机板固件未开源，手臂/头/脖子的主动控制仍不做。

- **轮询任务**：`robot_linkage`（优先级 2、核 0、栈 4096，`uart_init()` 之后启动）每 50ms 看一次
  `robot_driver` 缓存的状态帧；超过 100ms 没有新状态帧就发一帧非阻塞 `GET_STATUS`
  （`robot_request_status`），还没有任何状态帧时每 200ms 探一次。只有状态更新序号 `seq` 变化
  （真正收到新帧）才喂给状态机，避免状态帧停发时拿旧角度累计时间。
- **状态机**：`servo_linkage.h`（纯逻辑，主机单测在 `tests/host/pure/servo_linkage_test.cpp`），
  输入为状态帧四路舵机角度 `servo[0..3]`（左手臂 / 右手臂 / 脖子俯仰 / 脖子转动，0.1°）、
  `status` / `error_code` 和电量；所有判定都用相对基线的偏移，不假设舵机绝对零位。
- **基线与校准**：首次收到有效状态帧自动校准；`self.robot.calibrate_pose` 把当前姿态重新记为
  基线并清掉当前联动眼神/联动表情（调用前先把脖子摆正、手臂放下）。校准后才接上的舵机以第一次
  出现的位置为基线；某个字段缺失时该字段不参与判定（不用旧角度累计）。
- **判定与阈值**（全部常量在 `servo_linkage.h`，角度单位 0.1°、时间单位 ms）：

  | 行为 | 条件 | 眼睛 / 提示音 | 保持 |
  | --- | --- | --- | --- |
  | 脖子眼神 | 脖子转动偏离基线 ≥ 25°（`kNeckEngageD0`）持续 150ms（`kNeckDebounceMs`）→ 看向该侧；回到偏离 < 12°（`kNeckReleaseD0`）才回正 | `look_left` / `look_right`（写轮眼用 `sharingan_look_*`），无提示音、无时限 | 持续 |
  | 单臂挥手 | 单臂抬起后 900ms 窗口（`kWaveWindowMs`）内连续 2 次（`kWaveReversals`）反向摆动；单步 ≥ 6°（`kArmStepD0`），反向间隔 80ms（`kWaveMinReversalMs`）– 900ms；超过 900ms 的反向重新计数 | `winking` + `OGG_POPUP` | 2500ms |
  | 单臂举起 | 单臂偏离基线 ≥ 25°（`kArmRaiseD0`）算抬起、≤ 12°（`kArmRestD0`）算放下；稳定抬起 ≥ 700ms（`kArmHoldMs`）且最近 350ms（`kArmStillMs`）没有 ≥ 6° 摆动 | `happy` + `OGG_POPUP` | 2500ms |
  | 双臂举起 | 双臂同时抬起稳定 ≥ 400ms（`kBothArmsHoldMs`） | `loving` + `OGG_SUCCESS` | 2500ms |
  | 故障 / 急停 | `status` 为 2（异常）或 3（急停）或 `error_code != 0` 持续 300ms（`kFaultDebounceMs`） | `error_code == 5`（欠压）：`sleepy` + `OGG_LOW_BATTERY`；其余：`surprised` + `OGG_EXCLAMATION` | 4000ms |
  | 低电 | 电量 ≤ 15%（`kLowBatteryOnPercent`）持续 500ms（`kLowBatteryDebounceMs`）；回 ≥ 25%（`kLowBatteryOffPercent`）才解除锁存 | `sleepy` + `OGG_LOW_BATTERY` | 5000ms |

  - 方向约定：`kNeckYawSign = 1` 表示脖子转动角度相对基线增大 = 向右（`look_right`，机器人自身
    右侧）；真机相反就改成 `-1`（改完重跑主机测试并同步本说明）。
  - 每组手势只触发一次（闩锁），全部手臂放下后解除；挥手优先于单手举起，触发挥手后不再补触发
    举手；双臂放下其中一只后，剩下的手臂不再当作新的“单手举起”。故障/低电恢复前只提醒一次。
  - 脖子俯仰（`servo[2]`）只记录在 `self.robot.get_pose` 里，不驱动眼神：现有素材没有向上/向下
    看的眼神（想要俯仰联动需新增 `look_up` / `look_down` 素材）。
- **表情通道**：`SetLinkageReaction` 只接受 21 个服务端标准情绪词（含 11 个旧别名），按当前角色
  经 `ResolveOverride` 映射素材（正常角色按别名表；写轮眼 happy/winking 组 → `sharingan_happy`、
  angry → `sharingan_angry`，其余 → 三勾玉），素材缺失则拒绝。到时由显示类到期定时器清除并回到
  此刻该显示的表情；切换角色时联动通道保留并按新角色重新映射，到期时刻不变。
- **提示音**：只通过 `Application::Schedule` 在主任务里、设备处于待命（`kDeviceStateIdle`）且
  `IsPlaybackIdle()` 时播放；正在对话/唤醒应答/播放中就不响（眼睛仍照常联动，不补播）。
- **开关与查询**：`self.robot.set_pose_linkage` 的 `enabled` 为 `true/false`，开机默认开启；关闭后
  状态机仍跟踪最新姿态但不输出联动眼神/表情/提示音（关闭期间的手势/提醒事件不补播），重新打开
  时恢复当前脖子眼神。`self.robot.get_pose` 读取当前姿态与联动状态（脖子转动/俯仰相对基线的
  角度、左右手臂相对基线的角度与是否抬起、当前联动眼神、最近一次联动事件、开关）。

**真机确认要点（v0.7 候选）**

- 状态帧是否完整带 18 字节（`servo[0..3]`、`status`、`error_code`、`battery` 等）以及上报频率；
  若某些字段恒缺/不更新，联动的对应行为不会触发（`get_pose` 会显示“未收到角度”），先把实测
  状态帧日志/`get_message(all)` 结果反馈回来再调阈值或映射。
- 舵机角度方向：脖子向右转时角度是增大还是减小（决定 `kNeckYawSign` 是否取 `-1`）；手臂“抬起”
  相对放下时偏离基线的角度范围（当前 25° 进 / 12° 出是否合适）。
- `self.robot.get_pose` / `self.robot.calibrate_pose` / `self.robot.set_pose_linkage` 的语音触发与返回。
- 联动触发时眼睛与提示音是否正常、对话/唤醒应答期间提示音是否保持安静；`robot_linkage` 任务
  （优先级 2、核 0）是否影响显示刷新或串口接收（串口日志查 `posture linkage event=` /
  `posture gaze` / `linkage reaction`）。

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
