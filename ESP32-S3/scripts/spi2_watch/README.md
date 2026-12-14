## SPI2 偶发丢回调定位测试（T0–T6）

两块眼睛屏共用 SPI2，靠 DMA 完成中断回调放行下一块刷屏。偶发地某一块等不到回调：
超过 100 ms 记一次 `late`，等满 2 秒固件判定完成事件丢失并复位。本目录是它的长时
采集与分析工具，设计目标是**在另一台测试电脑上连续跑 72 小时**。

| 文件 | 用途 |
|---|---|
| `spi2_watch.py` | 采集 + 分析脚本，只依赖 `pyserial`；也可以脱离设备只对已有日志出报告 |
| `run_watch.bat` | 启动器：脚本异常退出后 5 秒自动重启；跑满时长或检测到 `STOP` 文件才结束 |

### 固件侧的埋点（`main/boards/qlb/yihezai/sync_flush.cc`）

- 每块刷屏的等待时间按时间戳拆成三段，用来区分“任务被抢占”和“总线/DMA/中断慢”：

  | 段 | 范围 | 这一段慢说明 |
  |---|---|---|
  | `cmd` | 提交 → DMA 挂上总线（发 CASET/RASET/RAMWR，在 LVGL 任务里轮询等结果） | LVGL 任务被抢占 |
  | `isr` | DMA 挂上总线 → 完成回调（纯 DMA 传输 + 中断响应，与任务调度无关） | 总线 / DMA / 中断响应有问题 |
  | `resume` | 完成回调 → LVGL 任务恢复 | LVGL 任务被抢占 |

- 每 10 秒的 `diag[屏名]` 行多了本次开机以来的等待统计：
  `max_wait_ms=` 最大等待，`wait_hist=a/b/c/d/e` 依次是 `<2 / 2~10 / 10~100 / 100~1000 / >1000 ms`
  的块数，`gives=` 完成回调的次数（应等于 `flushes`）；
  `cmd_max_ms= / cmd_ge10ms=`、`isr_max_ms= / isr_ge10ms=`、`resume_max_ms=` 是三段各自的最大值
  和其中 ≥10 ms 的块数（resume 只留最大值）。
- 超过 100 ms 才完成的块另打一条 `late flush completion after N ms (… cmd X ms + dma/isr Y ms + resume Z ms)`。
- 2 秒硬超时、复位之前抓现场并打进同一条 `flush completion lost` 日志：
  `trans_result`（驱动层有没有已完成的事务）、SPI2 的 `int_raw / int_ena / int_st / cmd /
  dma_conf / misc` 寄存器原值、`gives`、`task_core`、`isr_age_ms`。三种结果指向不同方向：

  | 现场 | 含义 |
  |---|---|
  | `trans_result=ESP_OK` | 事务已完成，只是回调/信号量没送到 → 回调链路 |
  | `ESP_ERR_TIMEOUT` 且 `int_raw` 的 bit12（trans_done）为 1 | 传输已结束但中断没被响应 → 中断被关 / 所在核被占 |
  | `ESP_ERR_TIMEOUT` 且 bit12 为 0 | 传输没发完或没启动 → 总线 / DMA / 屏幕时序 |

### 烧录后先验证一次（开发电脑）

烧录带埋点的固件后，用 `--reset` 让设备复位并从开机横幅开始采 3 分钟，确认日志格式能被识别：

    python spi2_watch.py COM16 --reset --hours 0.05

报告里应有 1 条 BOOT、1 条 RESET_REASON，各屏的 `cmd_max_ms / isr_max_ms / resume_max_ms`
有数值而不是 n/a。`--reset` 只用于这种单次验证：它靠拉 RTS 让设备复位，
不要和 `run_watch.bat` 一起用（启动器重启脚本时会再复位一次设备）。

### 测试电脑上的部署

1. **先在开发电脑上烧录带埋点的固件并按上面验证过**，再把设备接到测试电脑。
2. 测试电脑安装 Python 3（安装时勾选 *Add python.exe to PATH*），然后执行
   `pip install pyserial`。测试电脑不能联网的话，先在别的电脑上执行
   `pip download pyserial -d <目录>`，把目录拷过去后
   `pip install --no-index --find-links <目录> pyserial`。
3. 把本目录整个拷到测试电脑（路径最好纯英文）。
4. 设备接 USB，用 `python spi2_watch.py --list` 或设备管理器确认串口号。
5. 电源：接适配器；笔记本要把“合上盖子时”设成“不采取任何操作”。脚本运行期间会阻止
   系统自动休眠，屏幕可以照常关闭。
6. 启动：在资源管理器里打开 `spi2_watch` 目录，在地址栏输入 `cmd` 回车，然后执行
   `run_watch.bat COM16`（可加 `--hours 96`、`--out 目录名`）。窗口保持打开即可，可以最小化。
   需要开机自启就把 `run_watch.bat` 的快捷方式放进 `shell:startup`（快捷方式的目标里带上串口号）。
7. 看进度：输出目录里的 `status.txt`（10 秒刷新）和 `summary.txt`（5 分钟刷新）。
8. 停止：在输出目录里新建一个名为 `STOP` 的文件；或直接关窗口。
9. 窗口被关、电脑重启之后：按第 6 步重新启动（同一个输出目录），已有的数据会接着统计。
   不带参数双击 `run_watch.bat` 只会列出串口并提示用法，不会开始采集。
10. 结束后把整个输出目录压缩发回。拿到日志的一方用
    `python spi2_watch.py --report <输出目录>` 重新出报告，必要时直接看 `raw/` 里的原始日志。

### 输出目录里有什么

| 文件 | 内容 |
|---|---|
| `raw/serial_*.log` | 原始串口日志，每行前面是电脑时间；跨天或超过 200 MB 自动换文件 |
| `events.csv` | 事件表：BOOT / RESET / RESET_REASON / GAP / LATE / SOFT / LOST / GURU / ABORT / WDT / PANIC / RECONNECT |
| `samples.csv` | 每个 `diag` 行一条：累计值、自上一行的增量、等待直方图增量、三段的最大值与本区间新纪录、当时的 CPU 空闲率、最小空闲内存、设备状态（空闲/聆听/说话） |
| `hourly.csv` | 按小时汇总，用来看趋势和相关性 |
| `summary.txt` | 人读的报告，末尾有判读 |
| `status.txt` | 心跳 |
| `error.log` | 脚本自身的异常（正常情况下不存在） |

### 72 小时稳定性的设计

- 串口只读，DTR/RTS 保持释放（不加 `--reset` 时），打开串口不会让设备重启；设备复位、
  USB 重新枚举、端口被占用都会自动重连（每秒重试），断开超过 30 秒才记一次 `RECONNECT`。
- 设备平时每 10 秒必有输出；超过 120 秒一行都没有记一次 `GAP`（设备死机或 USB 断了）。
- 每次循环都调用 `SetThreadExecutionState` 阻止系统休眠。
- 内存里只留计数器，日志逐行落盘；超过 64 KB 没有换行的数据按一行落盘，缓冲不会无限增长。
- 脚本内部任何异常都会写 `error.log` 后自恢复；启动器重启脚本、或手动重新启动（同一个输出目录）
  都会先把 `raw/` 里已有的日志重放进统计，数字不从头算。
- 数据量：待机约 0.7 行/秒，72 小时约 25 MB。

### 结果怎么看

- `LOST` 事件条数 > 0：确实还能复现，看每条开头的 A / B / C 定方向。
- `LATE` > 0 但 `LOST` = 0：只剩“迟到”。每条 LATE 事件带三段拆分：`dma/isr` 大 = 完成回调
  本身来晚了（到 `raw/` 里按时间点看前后在做什么：flash 写、WiFi……）；`cmd` 或 `resume` 大
  = 只是 LVGL 任务被抢占，对同步刷屏无害。再到 `hourly.csv` / `samples.csv` 里找它和
  CPU 空闲率、内存的关系。
- 等待 ≥10 ms 的块：`summary.txt` 的判读部分按三段给了块数，重点是 **`DMA/中断响应 >=10 ms`
  这一项**。开发电脑上 1 小时实测（12-08，含 5 轮对话）：11.6 万次刷屏里 3.6% 的块 ≥10 ms，
  `dma/isr` 段 0 块（最大 2 ms），全部落在 `cmd` / `resume`——LVGL 任务被同核的 `audio_afe`
  抢占，最长 57 ms。72 小时里这一项仍为 0 是预期；一旦大于 0 才值得追。
- “按设备状态”一张表：慢块占比空闲时约 1.5%、聆听时约 3.7%、说话时约 6%（说话时表情动画
  的刷新率也最高，约 50 次/秒/屏，空闲约 23 次）。如果空闲时也明显偏高，说明另有原因。
- 全为 0：这段时间没复现。0 次事件只能给上限——`summary.txt` 末尾给出了“每百万笔发生率 < 3e6/N”。
- 计数器开机清零，报告里的次数一律按**采集期间**统计，设备中途重启不会漏掉或重复。
