# 修改说明（MODIFICATIONS）

本仓库 fork 自 [atomgit.com/ezbox/YiHeZai](https://atomgit.com/ezbox/YiHeZai)，基线为上游 `main` 分支提交 `6bd30d2`（2026-12-19）。
本文件按版本列出相对上游的全部改动，以满足根目录 [LICENSE](LICENSE)（开放原子开放硬件许可证 v1.0）第 3.1 条第 3 项对“修改说明”的要求。

> This is an unofficial community fork of `atomgit.com/ezbox/YiHeZai`. Every change made on top of
> the upstream baseline is listed below per version, as required by the root LICENSE
> (OpenAtom Open Hardware License v1.0, Section 3.1 item 3). The original copyright notices and
> license files are retained unchanged.

- 上游基线：`6bd30d2`（`git log upstream/main` 可见完整上游历史）
- 社区版固件版本号从 `2.4.101` 起编号，与官方 `2.4.x` 区分
- 未列出的文件均与上游基线逐字节一致

## v0.1（2026-12-26）

固件功能与上游一致，本版本只建立仓库、许可证合规和在线编译链路。

| 文件 | 改动 |
| --- | --- |
| `.github/workflows/build.yml` | 新增。GitHub Actions 在线编译：官方镜像 `espressif/idf:v6.0.2`，push 到 `main` 编译并上传产物，推送 `v*` 标签时创建 GitHub Release 并附固件包 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.0` 改为 `2.4.101` |
| `README.md` | 顶部新增“非官方社区修改版”声明和在线编译说明，其余内容未动 |
| `MODIFICATIONS.md` | 新增本文件 |

## v0.2（2026-12-26）

固件版本 `2.4.102`。眼睛表情整体重做，并支持左右眼显示不同画面。机器人控制、音频、
MCP 工具、网络与 OTA 逻辑均未改动。

| 文件 | 改动 |
| --- | --- |
| `ESP32-S3/main/boards/qlb/yihezai/tools/gen_eyes.py` | 新增。参数化表情生成器（依赖 Pillow）：按眼皮、视线、瞳孔形状和配件逐帧渲染 21 种情绪，易橙虹膜，导出 GIF 并调用 `gif_to_rgb565.py` 生成 `.rle`。上游的美术 GIF 不再使用 |
| `ESP32-S3/main/boards/qlb/yihezai/assets/emotions/*.rle` | 上游 42 个情绪素材全部替换为生成器输出：21 个 `<情绪>_right.rle` + 15 个 `<情绪>_left.rle`，共 610,880 字节（上游 1,676,760 字节） |
| `ESP32-S3/main/boards/qlb/yihezai/assets/right_eye.rle` | 开机默认眼改为 neutral 的主屏素材，37,416 字节（上游 154,436 字节） |
| `ESP32-S3/main/boards/qlb/yihezai/assets/left_eye.rle` | 删除（上游代码已不引用，也未打包） |
| `ESP32-S3/main/boards/qlb/yihezai/tools/*.gif` | 源 GIF 全部替换为生成器输出；删除 `left_eye_blink.gif`、`right_eye_look.gif` 和不再有左眼素材的情绪对应的 `<情绪>_left.gif` |
| `ESP32-S3/main/boards/qlb/yihezai/tools/preview_all.png` | 替换为新表情总览图 |
| `ESP32-S3/main/boards/qlb/yihezai/yihezai_eye_display.cc` | `ApplyEmotionEyes`：副屏优先加载 `<情绪>_left.rle`，没有时才与主屏共用 `_right`（上游两屏固定共用 `_right`）；切换前调用 `EyeGif::RebaseTimeline()` |
| `ESP32-S3/main/boards/qlb/yihezai/eye_gif.h`、`eye_gif.cc` | 新增 `EyeGif::RebaseTimeline()`：情绪切换时把公共时间线原点移到当前时刻，新动画从第 0 帧播起（上游会落在随循环长度而变的相位上） |
| `ESP32-S3/main/boards/qlb/yihezai/secondary_display.h`、`secondary_display.cc`、`ESP32-S3/main/CMakeLists.txt` | 只更新了素材来源的注释，代码和构建逻辑未变 |
| `ESP32-S3/main/boards/qlb/yihezai/README.md` | 更新过时描述：素材管线、情绪素材、眼模式（原“两阶段显示”一节）、共享时间线调度 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.101` 改为 `2.4.102` |

## v0.3（2026-12-27）

固件版本 `2.4.103`。新增按名字点表情的 MCP 工具 `self.eyes.set_expression`。表情素材、
机器人控制、音频、网络与 OTA 逻辑均未改动。

| 文件 | 改动 |
| --- | --- |
| `ESP32-S3/main/boards/qlb/yihezai/eye_expression.h` | 新增。表情选择的纯逻辑（临时表情优先于下发的情绪），不依赖 ESP-IDF |
| `ESP32-S3/main/boards/qlb/yihezai/yihezai_eye_display.h`、`yihezai_eye_display.cc` | 新增临时表情机制 `SetExpressionOverride`（立即切换、保持指定毫秒数、到时恢复，期间下发情绪不打断）；`SetEmotion` 改为记录情绪后统一由 `RefreshEyes` 决定显示；新增一个到时清除用的 `esp_timer` |
| `ESP32-S3/main/boards/qlb/yihezai/YiHezai.cc` | 新增 MCP 工具 `self.eyes.set_expression`（参数 `expression`、`duration_ms`）及表情清单 `kExpressionHelp` |
| `ESP32-S3/main/boards/qlb/yihezai/tools/gen_eyes.py` | 只在文件头注释里加了一句：改情绪表时要同步修改 `YiHezai.cc` 的 `kExpressionHelp` |
| `ESP32-S3/main/boards/qlb/yihezai/README.md` | 工具表加入新工具；目录结构加入 `eye_expression.h`；新增「表情怎么被触发」一节 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.102` 改为 `2.4.103` |

## v0.4（2026-12-27）

固件版本 `2.4.104`。两部分改动：**修正左右眼素材画反**（v0.2、v0.3 的真机问题），
以及**状态联动**（聆听中、唤醒应答、转向时眼神跟随）。机器人控制、音频、网络与 OTA 逻辑均未改动。

| 文件 | 改动 |
| --- | --- |
| `ESP32-S3/main/boards/qlb/yihezai/tools/gen_eyes.py` | 左右约定改正：v0.2/v0.3 假设主屏是机器人的右眼、内侧在画面右侧，真机上主屏的画面左侧朝向另一只眼，结果两眼的内外侧整体画反（斗鸡眼变成往外看、困的 Z 出现在两眼之间）。现在主屏素材（`_right`）按"内侧在画面左侧"画，副屏素材（`_left`）相反；预览图按观众视角排列。另新增 3 个状态表情 `listening`、`look_left`、`look_right` |
| `ESP32-S3/main/boards/qlb/yihezai/assets/emotions/*.rle` | 重新生成：有独立左眼素材的 15 种情绪里，14 种的两个文件都变了（共 28 个），`winking` 的画面不受内外侧影响、没有变化；两眼共用素材的 6 种情绪和开机默认眼逐字节不变。新增 `listening_right.rle`、`look_left_right.rle`、`look_right_right.rle`。共 39 个文件 634,754 字节 |
| `ESP32-S3/main/boards/qlb/yihezai/tools/*.gif`、`preview_all.png` | 源 GIF 与预览图随素材重新生成 |
| `ESP32-S3/main/boards/qlb/yihezai/eye_expression.h` | 表情选择加入对话状态和眼神：优先级为临时表情 > 眼神跟随 > 聆听中 > 下发的情绪；新增状态表情的名字、唤醒应答（`surprised` 0.5 秒）和眼神保持时长（10 秒）的常量、`WantsWakeAck` |
| `ESP32-S3/main/boards/qlb/yihezai/yihezai_eye_display.h`、`yihezai_eye_display.cc` | `SetStatus` 把状态字翻译成对话状态并联动表情（进入"连接中"触发唤醒应答）；新增 `SetMotionGaze`（转向时看向一侧，到时或收到停止时回正）；临时表情和眼神共用一个"最早到期"的 `esp_timer`（替换 v0.3 的临时表情定时器）；更正注释里"机器人的右眼"的说法 |
| `ESP32-S3/main/boards/qlb/yihezai/YiHezai.cc` | `self.robot.basic_control` 成功执行后调用 `SetMotionGaze`：`turn_left`/`turn_right` 看向对应一侧，其余动作回正 |
| `ESP32-S3/main/boards/qlb/yihezai/README.md` | 左右约定改为观众视角的说明；「表情怎么被触发」改写为完整的优先级和状态联动说明；素材数量与状态表情 |
| `ESP32-S3/main/CMakeLists.txt` | 只更新了素材数量和状态表情的注释，构建逻辑未变 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.103` 改为 `2.4.104` |

## v0.5（2026-12-28）

固件版本 `2.4.105`。按项目所有者提供的 7 张参考图加入写轮眼系列素材，并新增“正常角色 / 写轮眼角色”两角色切换：正常角色保持 v0.4 的 21 种情绪 + 3 个状态表情不变；写轮眼角色以三勾玉写轮眼为默认，配少量偏激进的专属表情，并支持临时点名的瞳术表情（万花筒写轮眼、永恒万花筒写轮眼、轮回眼）；每次叫醒（进入“连接中”）先复位为正常角色再触发唤醒应答。机器人控制、音频、网络与 OTA 逻辑均未改动，原有 39 个表情素材和开机默认眼逐字节不变。

| 文件 | 改动 |
| --- | --- |
| `ESP32-S3/main/boards/qlb/yihezai/eye_expression.h` | 新增 `Character`（`normal` / `sharingan`，默认 `normal`）、`ParseCharacter`、`CharacterName`、`IsStandardEmotion`、`SharinganAsset`、`ResolveOverride`；`State` 增加 `character` 成员（默认正常角色）。正常角色只接受 21 个标准情绪且 `Select` 结果与 v0.4 逐项一致，拒绝瞳术名、`furious` 和内部素材名；写轮眼角色按 5 组映射 21 个情绪（happy/laughing/funny/silly/winking → `sharingan_happy`，angry/furious → `sharingan_angry`，surprised/shocked → `sharingan_surprised`，其余标准情绪与未知词回退 `sharingan_3tomoe`），聆听中复用 `sharingan_3tomoe`，转向眼神用 `sharingan_look_left` / `sharingan_look_right`；仅写轮眼角色接受 `furious` 与 `mangekyo` / `eternal_mangekyo` / `rinnegan` 临时点名 |
| `ESP32-S3/main/boards/qlb/yihezai/yihezai_eye_display.h`、`yihezai_eye_display.cc` | 新增 `SetCharacter`（无效角色名拒绝且不改画面；切换成功清空生效中的临时表情、到期时刻与定时器并刷新双眼；已是该角色时不重建、不打断当前显示）；`SetOverrideLocked` 按当前角色经 `ResolveOverride` 解析语义名并校验对应素材存在；`SetStatus` 进入“连接中”时仅当当前为写轮眼角色先复位 `normal` 并清掉临时表情/瞳术及其定时器，再触发唤醒应答（原本正常角色且正显示临时表情时保持 v0.4 行为不抢画面）；`ApplyEmotionEyes` 角色回退链改为“目标素材 → 角色默认（`sharingan_3tomoe` / `neutral`）→ 全局 `neutral` → 保持当前” |
| `ESP32-S3/main/boards/qlb/yihezai/YiHezai.cc` | 新增 MCP 工具 `self.eyes.set_character`（`character` 取 `normal` / `sharingan`），描述包含语音触发说法、写轮眼角色下的瞳术表情与叫醒复位规则；`kExpressionHelp` 恢复为 21 个标准情绪（不再列任何瞳术名或状态表情）；`self.eyes.set_expression` 描述说明正常角色只认 21 情绪，写轮眼角色下情绪按写轮眼风格显示，另可点 `furious`、`mangekyo`、`eternal_mangekyo`、`rinnegan`，默认保持 5 秒后恢复到当前角色此刻的表情 |
| `ESP32-S3/main/boards/qlb/yihezai/tools/gen_eyes.py` | `SHARINGAN_STYLES` 精简为 4 个瞳术素材：`sharingan_3tomoe`（18 帧 × 6.67°，120° 周期，1440ms）、`mangekyo`（18 帧 × 3.33°，60° 周期，1440ms）、`eternal_mangekyo`（24 帧 × 5°，120° 周期，1920ms）、`rinnegan`（淡紫灰虹膜、细紫灰外缘、6 重黑色正圆同心环、小瞳孔，静止单帧 80ms，不加扫光/高光）；图案按参考图逐像素测量绘制，保留的 4 个素材图案与动画不变。新增 `SHARINGAN_EXPRESSIONS` 5 个写轮眼专属表情（6 个文件）：`sharingan_happy`（18 帧旋转，眯眼冷笑）、`sharingan_angry`（18 帧旋转，压低压窄的上眼皮 + 强倾斜 + 轻微抖动，左右眼倾斜镜像，输出 `_right` + `_left`）、`sharingan_surprised`（18 帧旋转，睁大眼并略缩虹膜）、`sharingan_look_left` / `sharingan_look_right`（视线 ±0.8，静止单帧，与正常角色转向方向一致）；写轮眼表情只用三勾玉 + 眼部动作，不加大号贴纸；生成后清理 3 个废弃素材及 GIF |
| `ESP32-S3/main/boards/qlb/yihezai/assets/emotions/*.rle` | 删除不再使用的 `sharingan_1tomoe_right.rle`（306,920）、`sharingan_2tomoe_right.rle`（206,916）、`rinne_sharingan_right.rle`（399,220），释放 913,056 字节；新增 `sharingan_happy_right.rle`（176,156）、`sharingan_angry_right.rle`（182,952）、`sharingan_angry_left.rle`（137,836）、`sharingan_surprised_right.rle`（216,148）、`sharingan_look_left_right.rle`（12,634）、`sharingan_look_right_right.rle`（12,570），6 个共 738,296 字节；保留的 `sharingan_3tomoe_right.rle`（235,252）、`mangekyo_right.rle`（204,120）、`eternal_mangekyo_right.rle`（271,200）、`rinnegan_right.rle`（18,270）逐字节不变。最终共 49 个文件 2,101,892 字节（约 2.10MB） |
| `ESP32-S3/main/boards/qlb/yihezai/tools/*.gif`、`preview_all.png` | 删除 3 个废弃素材的源 GIF，新增 6 个写轮眼表情源 GIF，刷新总览图 |
| `ESP32-S3/main/boards/qlb/yihezai/README.md` | 工具表加入 `self.eyes.set_character` 并更新 `self.eyes.set_expression`；目录结构、素材数量与体积更新为 49 个约 2.10MB（2,101,892 字节）；新增「两种角色：正常角色与写轮眼角色」说明映射组、瞳术表情、回退链、图案与旋转；重写「表情怎么被触发」补充按角色校验与唤醒复位顺序；标注固件版本 2.4.105 |
| `ESP32-S3/main/CMakeLists.txt` | 只更新素材清单、数量与体积注释（49 个约 2.10MB），构建逻辑未变 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.104` 改为 `2.4.105` |

## v0.6（2026-12-29）

固件版本 `2.4.106`。精简眼睛素材：正常角色表情从 21 种减到 10 种，被删的 11 个旧情绪词仍接受并作为别名映射到保留的表情；写轮眼角色删掉 `sharingan_surprised`（惊讶回退三勾玉），只保留 `sharingan_3tomoe`、`mangekyo`、`eternal_mangekyo`、`rinnegan`、`sharingan_happy`、`sharingan_angry`、`sharingan_look_left`、`sharingan_look_right`；修正眼皮倾斜公式丢失横向符号导致左右眼变成拱形/凹口（写轮眼愤怒看起来一只三角朝上、一只朝下）的问题，正常角色的 `angry`、`sad` 也随之变为正确的左右镜像倾斜。行为与 v0.5 一致的部分：正常角色默认表情、唤醒应答、3 个状态表情、瞳术表情、叫醒复位角色、MCP 工具入参与 `duration_ms` 都不变；机器人控制、音频、网络与 OTA 逻辑未动，开机默认眼 `assets/right_eye.rle` 逐字节不变。

| 文件 | 改动 |
| --- | --- |
| `ESP32-S3/main/boards/qlb/yihezai/eye_expression.h` | 新增 `IsKeptEmotion`（保留的 10 种：neutral / happy / sad / angry / surprised / thinking / sleepy / loving / winking / cool）、`IsLegacyEmotion`（被精简的 11 个旧词）和 `NormalAsset`（旧别名映射：laughing/funny/silly/delicious → happy，crying → sad，shocked → surprised，kissy → loving，confident → cool，confused → thinking，embarrassed/relaxed → neutral；保留词和其他词原样返回）；`IsStandardEmotion` 改为两者并集（仍为 21 个标准情绪词）；`ResolveOverride` 正常角色和写轮眼角色都接受 21 个词，正常角色经 `NormalAsset` 解析；`SharinganAsset` 去掉 `sharingan_surprised`（surprised/shocked 与其余未映射情绪、未知词一起回退 `sharingan_3tomoe`），`sharingan_happy` 组补上 `delicious`；`Select` 正常角色路径经 `NormalAsset` 映射，写轮眼路径不变 |
| `ESP32-S3/main/boards/qlb/yihezai/YiHezai.cc` | `kExpressionHelp` 改为 10 个保留情绪（neutral / happy / sad / angry / surprised / thinking / sleepy / loving / winking / cool）；`self.eyes.set_character` 描述改为“只显示 10 种普通情绪”；`self.eyes.set_expression` 描述说明正常角色用 10 个保留名、11 个旧名仍接受并映射到保留的表情，写轮眼角色下愉悦组显示写轮眼冷笑、angry/furious 显示写轮眼生气、其余回退三勾玉；工具名、参数和默认值未变 |
| `ESP32-S3/main/boards/qlb/yihezai/yihezai_eye_display.cc`、`.h` | 只更新注释（正常角色保留 10 种情绪、旧别名映射），显示逻辑未变 |
| `ESP32-S3/main/boards/qlb/yihezai/tools/gen_eyes.py` | 修正 `render_eye()` 上下眼皮倾斜公式：由 `side * min(abs(x), A) / A` 改为带符号的 `side * max(-1.0, min(1.0, x / A))`，左右眼成为真正的镜像倾斜（外眼角高、内眼角低），同时修正正常 `angry`、`sad` 和写轮眼 `sharingan_angry` 的画面；`EXPRESSIONS` 减为 10 种（neutral / happy / loving / winking / cool / thinking / sleepy / sad / angry / surprised），删除被精简的 11 种表情定义；`SHARINGAN_EXPRESSIONS` 删除 `sharingan_surprised`；文件头与预览注释同步更新 |
| `ESP32-S3/main/boards/qlb/yihezai/assets/emotions/*.rle` | 删除 21 个不再使用的素材：`confident_left/right`（27,986 + 25,466）、`confused_left/right`（28,068 + 2,046）、`crying_left/right`（6,512 + 7,108）、`delicious_left/right`（25,232 × 2）、`embarrassed_left/right`（18,512 + 18,480）、`funny_left/right`（13,660 + 4,300）、`kissy_left/right`（19,076 × 2）、`laughing_left/right`（10,740 × 2）、`relaxed_right`（9,596）、`shocked_right`（24,336）、`silly_left/right`（18,852 + 18,328）、`sharingan_surprised_right`（216,148），共释放 549,494 字节；重新生成并覆盖 `angry_left/right`（25,988 + 25,860，原 27,260 + 24,548）、`sad_left/right`（26,534 + 27,138，原 25,258 + 28,546）、`sharingan_angry_left/right`（160,244 + 160,724，原 137,836 + 182,952），6 个文件净增 88 字节；其余 22 个素材逐字节不变。最终共 28 个文件 1,552,486 字节（约 1.55MB）：正常角色 10 情绪（16 个文件 276,854 字节）+ 3 状态（3 个文件 24,462 字节），写轮眼 8 个素材（9 个文件 1,251,170 字节） |
| `ESP32-S3/main/boards/qlb/yihezai/tools/*.gif`、`preview_all.png` | 删除 21 个被精简素材的源 GIF，重新生成 6 个受影响素材的源 GIF，刷新 `preview_all.png`（按保留清单顺序展示 21 个表情） |
| `ESP32-S3/main/boards/qlb/yihezai/README.md` | 工具表、目录结构、素材管线、两种角色与触发顺序全面更新为 10 个保留情绪 + 11 个旧别名、写轮眼 8 个素材 28 个文件约 1.55MB（1,552,486 字节）、`sharingan_surprised` 已删除；记录 v0.6 修正眼皮倾斜符号 bug；标注固件版本 2.4.106 |
| `ESP32-S3/main/CMakeLists.txt` | 只更新素材清单、数量与体积注释（正常 10 情绪 + 3 状态 + 写轮眼 8 个素材，共 28 个约 1.55MB / 1,552,486 字节），构建逻辑未变 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.105` 改为 `2.4.106` |

## v0.7（2026-12-30）

固件版本 `2.4.107`。新增**只读姿态联动**：只消费舵机板状态帧（四路舵机角度、运行状态/错误码、电量）驱动眼神、短时表情与提示音，不发送任何舵机控制命令，不修改也不逆向 `AA 55` 帧协议（只沿用既有 `GET_STATUS` 查询帧）。机器人控制、音频、网络、OTA、全部 28 个表情素材与开机默认眼逐字节不变。

| 文件 | 改动 |
| --- | --- |
| `ESP32-S3/main/boards/qlb/yihezai/servo_linkage.h` | 新增。只读姿态联动纯逻辑状态机（不依赖 ESP-IDF，可在主机上单测）：`Input`/`Output`/`Status`/`Linkage`、`Calibrate`/`Update`/`GetStatus`、`Event`/`Sound` 与 `EventName`/`SoundName`。首次有效状态帧自动校准，各关节只用工况相对基线的偏移（校准后新接上的舵机以首次出现位置为基线；字段缺失时不用旧角度累计）。脖子转动偏离基线 ≥25° 持续 150ms → 眼神看向该侧，回到偏离 <12° 才回正（迟滞）；手臂偏离 ≥25° 算抬起、≤12° 算放下，单臂抬起后 900ms 窗口内连续 2 次反向有效摆动（单步 ≥6°、反向间隔 80–900ms）→ 挥手 `winking`；单臂稳定抬起 ≥700ms 且最近 350ms 无 ≥6° 摆动 → `happy`；双臂同时稳定抬起 ≥400ms → `loving`；手势表情保持 2500ms，每组抬手只触发一次，全部放下后解除（挥手优先于举手；双臂放下一只后剩余手臂不再补触发单手）。异常/急停/错误码非 0 持续 300ms → 错误码 5（欠压）`sleepy`+低电音、其余 `surprised`+警告音（保持 4000ms，恢复前只提醒一次）；电量 ≤15% 持续 500ms → `sleepy`+低电音（保持 5000ms，回 ≥25% 解除锁存）。方向常量 `kNeckYawSign = 1`（角度增大 = 向右）及全部阈值均集中在文件头 |
| `ESP32-S3/main/boards/qlb/yihezai/robot_driver.h`、`.cc` | 新增 `robot_get_state_seq`（锁内读最新状态与状态更新序号 `s_state_seq`，非阻塞）与 `robot_request_status`（只发一帧 `GET_STATUS` 查询帧、不等待应答、非阻塞）；既有帧收发、解析与状态缓存逻辑未变 |
| `ESP32-S3/main/boards/qlb/yihezai/eye_expression.h` | `State` 增加 `linkage_expression`（姿态联动短时表情，标准情绪词）与 `posture_gaze`（脖子联动眼神）；`Select` 优先级扩展为：临时表情 > 手动转向眼神 > 姿态联动短时表情 > 姿态联动眼神 > 聆听中 > 下发情绪；联动表情经 `ResolveOverride` 按当前角色映射（写轮眼 happy/winking 组 → `sharingan_happy`、angry → `sharingan_angry`、其余 → 三勾玉）；没有联动输入时 v0.4–v0.6 的各项选择结果不变 |
| `ESP32-S3/main/boards/qlb/yihezai/yihezai_eye_display.h`、`.cc` | 新增 `SetPostureGaze`（只改 `posture_gaze` 并刷新，无独立到期时刻）、`SetLinkageReaction`（只接受 21 个服务端标准情绪词，按当前角色解析并校验 `_right.rle` 素材存在，记录 `linkage_deadline_us_` 并排到期定时器）、`ClearLinkageReaction`；`ScheduleExpiry`/`ExpireDueExpressions` 纳入联动表情到期并带 `now >= linkage_deadline_us_` 竞态保护；`SetStatus` 进入“连接中”时清掉联动短时表情（不动用户临时表情，联动眼神保留）；`SetCharacter` 保留联动通道并按新角色重新映射（到期时刻不变）；`SetEmotion`、`SetMotionGaze`、唤醒应答与角色复位逻辑未变 |
| `ESP32-S3/main/boards/qlb/yihezai/YiHezai.cc` | 新增 `MakeLinkageInput`/`LinkageEventChinese`/`LinkageGazeChinese`/`LinkageSoundAsset`；只读轮询任务 `PostureLinkageLoop`（`robot_linkage`，优先级 2、核 0、栈 4096，`uart_init()` 之后启动；50ms 周期，超过 100ms 没有新状态帧发一帧非阻塞 `GET_STATUS`，还没有状态帧时 200ms 探一次，只在状态序号 `seq` 变化时喂状态机）；`ApplyLinkageOutput` 驱动 `SetPostureGaze`/`SetLinkageReaction`，提示音经 `Application::Schedule` 仅当设备待命且 `IsPlaybackIdle()` 时播放；新增 MCP 工具 `self.robot.get_pose`、`self.robot.calibrate_pose`（把当前姿态记为基线并清联动眼神/联动表情）、`self.robot.set_pose_linkage`（`enabled` 布尔，默认开启；关闭时清联动眼神/短时表情且不补播关闭期间事件，重新打开恢复当前脖子眼神） |
| `ESP32-S3/main/boards/qlb/yihezai/README.md` | 工具表加入 3 个姿态联动工具；目录结构加入 `servo_linkage.h`；触发顺序更新为 6 级并补充唤醒清联动表情说明；新增「只读姿态联动（v0.7）」说明轮询任务、基线校准、判定阈值表、方向常量、表情通道、提示音条件、开关与真机确认要点；标注固件版本 2.4.107 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.106` 改为 `2.4.107` |

## v0.8（2026-12-30）

固件版本 `2.4.108`。新增三块内容玩法：**预置表情序列 / 写轮眼进化与“月读/天照”等瞳术口令演出**（A1+A7）、**待机与时段小动作**（A3）、**分级电量提醒**（A6）。不新增素材与音频，复用现有 28 个表情 RLE 与内置提示音；机器人控制、状态帧协议、音频、网络与 OTA 逻辑均未改动，全部 28 个表情素材与开机默认眼逐字节不变。

| 文件 | 改动 |
| --- | --- |
| `ESP32-S3/main/boards/qlb/yihezai/eye_sequence.h` | 新增。预置表情序列时间线纯逻辑（不依赖 ESP-IDF）：`Step`/`Plan`/`Scene`、`ParseScene`/`SceneName`/`SceneForcesSharingan`/`GetPlan`/`TotalDurationMs`。7 个只读预置场景（不接受任意脚本）：`sharingan_evolution`（写轮眼生气 600 → 三勾玉 700 → 万花筒 700 → 永恒万花筒 800 → 轮回眼 1200，共 4000ms）、`tsukuyomi`（万花筒 500 → 三勾玉 250 → 万花筒 500 → 永恒万花筒 700 → 轮回眼 900，共 2850ms）、`amaterasu`（写轮眼生气 400 → 万花筒 500 → 永恒万花筒 600 → 轮回眼 1000，共 2500ms）、`susanoo`（永恒万花筒 600 → 轮回眼 900 → 永恒万花筒 600 → 写轮眼生气 600，共 2700ms）、`rollercoaster`（开心/生气/难过/惊讶/喜欢，500/500/500/600/700，共 2800ms）、`welcome`（开心 500 → 眨眼 600 → 喜欢 800，共 1900ms）、`goodnight`（困 1200 → 眨眼 500 → 困 1500，共 3200ms）；前 4 个写轮眼/瞳术场景 `SceneForcesSharingan` 为真（播放期间强制写轮眼角色） |
| `ESP32-S3/main/boards/qlb/yihezai/idle_actions.h` | 新增。待机小动作调度器纯逻辑（不依赖 ESP-IDF）：`Scheduler::Tick(now_ms, allowed, wall_clock_valid, hour)` 与 `Reset`。连续满足待机条件满 20 秒（`kFirstDelayMs`）触发第一次，之后每隔 30 秒（`kIntervalMs`）一次，每次动作 1200ms（`kActionMs`）；不满足条件立即重置空闲计时（轮转索引保留，`Reset` 才清零）。本地时间有效时按时段：23–5 点 `sleepy`、6–8 点 `happy`、12–13 点 `sleepy`、18–22 点 `loving`/`happy` 交替、其余白天 `winking`/`thinking`/`happy` 轮换；时间无效时按开机计时轮转 `winking → thinking → happy → loving → sleepy` |
| `ESP32-S3/main/boards/qlb/yihezai/eye_expression.h` | `State` 增加 `sequence_expression`（序列当前一步）与 `idle_expression`（待机小动作）；`Select` 优先级扩展为 8 级：临时表情 > 序列演出 > 手动转向眼神 > 姿态联动短时表情 > 姿态联动眼神 > 聆听中 > 待机小动作 > 下发情绪；序列步骤与待机小动作都经 `ResolveOverride` 按当前角色映射（正常角色经别名表，写轮眼按两组映射并回退三勾玉）；无新输入时 v0.4–v0.7 的结果不变；文件头优先级注释同步更新 |
| `ESP32-S3/main/boards/qlb/yihezai/yihezai_eye_display.h`、`.cc` | 新增 `PlaySequence`：开始前按目标角色（写轮眼/瞳术场景为 `sharingan`，其余为当前角色）逐步校验语义名可解析、`<素材>_right.rle` 存在且单步时长 ≥ 50ms，任一步不满足整体拒绝且不改画面；成功后清掉临时表情与待机小动作、记录演出前角色（在播另一个序列时保留最初的演出前角色）并立即播第一步，按 `sequence_step_deadline_us_` 连续推进（到期回调迟到时按截止时刻跨过步骤不补播），播完恢复演出前角色。新增 `SetIdleExpression` / `CanShowIdleExpression`：仅最近状态字为“待命”（`standby_`）且无临时表情/序列/联动表情/手动眼神/联动眼神/非 `kOther` 状态/已有待机小动作时接受，只认 21 个标准情绪词并校验素材，立即显示 `duration_ms` 后到期回到此刻表情。新增 `ClearSequenceLocked` / `ClearIdleLocked`；`ScheduleExpiry`/`ExpireDueExpressions` 把序列步骤与待机小动作纳入同一个“最早到期”定时器（总数仍为 2 个）。`SetExpressionOverride` 打断序列/待机（保留当前角色，不恢复演出前角色）；`SetCharacter` 清序列/待机；`SetStatus` 任何非“待命”状态字清待机，进入“连接中”清序列后再按既有规则复位正常角色/唤醒应答，并在末尾统一重排到期定时器。`SetPostureGaze`/`SetMotionGaze`/`SetLinkageReaction`/`ClearLinkageReaction` 保留既有行为 |
| `ESP32-S3/main/boards/qlb/yihezai/servo_linkage.h` | 根据 v0.7 真机反馈把方向常量 `kNeckYawSign` 由 `1` 改为 `-1`（实机确认脖子向机器人左侧转时状态帧角度增大，原方向与真机相反）；电量提醒升级为分级：`kBatteryWarnOnPercent = 30`、`kBatteryWarnOffPercent = 40`、`kBatteryWarnDebounceMs = 500`、`kBatteryWarnRepeatMs = 10 分钟`、`kLowBatteryRepeatMs = 5 分钟`、`kBatteryWarnReactionMs = 3000`；新增 `Event::kBatteryWarn`、`BatteryLevel`（`kNone`/`kWarn`/`kLow`）、`BatteryLevelName` 与 `Status::battery_level`；`UpdateLowBattery` 改为 `UpdateBattery`：≤15% 强提醒（`sleepy` + 低电音 5000ms，≥25% 解锁，在 ≤15% 期间每 5 分钟重复）；16%–30% 轻提醒（`thinking` + popup 3000ms，≥40% 解锁，在 16%–30% 期间每 10 分钟重复）；触发强提醒时同时锁存轻提醒并刷新轻提醒重复基准，每次低电强提醒（含重复）也刷新该基准；16%–24% 低电锁存未解除期间既不重复强提醒也不叠发轻提醒；两档各 500ms 持续去抖，回到阈值上方取消未满去抖的待确认；`Calibrate` 清零新增状态；`GetStatus().battery_level` 低电优先 |
| `ESP32-S3/main/boards/qlb/yihezai/YiHezai.cc` | 新增 `SceneSoundAsset`（序列提示音：写轮眼进化/月读/天照 `OGG_EXCLAMATION`，须佐能乎 `OGG_SUCCESS`，情绪过山车/欢迎 `OGG_POPUP`，晚安不响）与 `IdleWallClock`（`time(nullptr) >= 1700000000` 且 `localtime_r` 成功才视为已通过 OTA 对时，输出小时）；`PostureLinkageLoop` 末尾接入 `idle_scheduler_`，以设备 `kDeviceStateIdle` 且 `display_->CanShowIdleExpression()` 作为 allowed，产生动作后经 `Application::Schedule` 在主任务再次确认待命与 `IsPlaybackIdle()` 再调用 `SetIdleExpression`（不响提示音，日志 `idle action=...`）；新增第 9 个 MCP 工具 `self.eyes.play_sequence`（`scene` 转小写，调用 `PlaySequence`，失败返回 7 个可用场景名；成功后按 `SceneSoundAsset` 经 `Application::Schedule` 在主任务、待命且播放空闲时播提示音）；`LinkageEventChinese`/`EventText` 处理 `kBatteryWarn`（“电量偏低提醒”/`battery_warn`）；`get_pose` 文案在电量后追加“电量提醒：正常/偏低提醒/低电提醒”，并按 v0.7 真机反馈在脖子与左右手臂的相对基线角度后同时给出状态帧里的原始角度（“状态帧原始 X.X 度”，当前帧没带该字段时显示“当前状态帧未带该字段”）；include `eye_sequence.h`、`idle_actions.h`、`<ctime>` |
| `ESP32-S3/main/boards/qlb/yihezai/robot_driver.cc` | 协议、解析与缓存逻辑未变；按 v0.7 真机反馈（调整手臂后 `get_pose` 仍只读到 0 度）增加诊断日志：仅在首次收帧、帧长变化或四路舵机原始角度/连接状态变化时打一条 `ESP_LOGI`：`State frame len=.. servo raw(0.1deg): L=.. R=.. pitch=.. yaw=.. (-1=未接/未带)`，不随周期状态帧刷屏 |
| `ESP32-S3/main/boards/qlb/yihezai/README.md` | 工具表加入 `self.eyes.play_sequence`（共 9 个工具）并补充 `get_pose` 电量档位；目录结构加入 `eye_sequence.h`、`idle_actions.h`；触发顺序更新为 8 级并补充序列/待机/打断/角色恢复说明；新增「预置表情序列 / 瞳术口令演出（v0.8）」「待机与时段小动作（v0.8）」「分级电量提醒（v0.8）」章节；只读联动阈值表更新低电并新增电量偏低一行；标注固件版本 v0.8 / 2.4.108 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.107` 改为 `2.4.108` |

**v0.7 真机反馈修正（并入 v0.8）**

- 脖子眼神方向相反：实机确认脖子向机器人左侧转时状态帧脖子角度增大，`kNeckYawSign` 由 `1` 改为 `-1`；`get_pose` 的相对角度符号随之翻转，原始角度不变。若后续硬件安装方向变化，改回 `+1` 并同步测试与 README。
- 手臂一直只读到 0 度：已核对 `robot_driver.cc` 状态帧解析偏移（status/error/voltage 2B/temp 1B/4×servo 2B 大端、`0xFFFF` 表示未接、2×wheel 2B、battery 1B，共 18 字节）与 `MakeLinkageInput` 映射（`servo[0]`=左手臂、`servo[1]`=右手臂）无偏移错误；`get_pose` 显示的是相对基线的偏移。若状态帧的 `servo[0]/[1]` 本身恒为 0，则只读固件无法从恒 0 字段算出抬手。已在 `get_pose` 增加原始角度显示，并在 `robot_driver.cc` 增加舵机原始角度变化日志，待项目所有者真机用 `get_message(servo)`/串口日志确认舵机板状态帧是否上报手臂角度。
