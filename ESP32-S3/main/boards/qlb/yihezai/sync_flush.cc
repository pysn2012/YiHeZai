#include "sync_flush.h"

// v3 适配：本 LVGL 版本未提供 lv_display_get_flush_cb 公共 API，读私有结构体的
// flush_cb 字段（esp_lvgl_port 装回调写的正是这个字段；LVGL 组件把 /src 挂进了
// include 路径，v2 已实测可编可跑）
#include "display/lv_display_private.h"

#include <esp_err.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>

// 完成事件丢失时读取驱动层的事务结果和 SPI2 的中断/命令寄存器，给定位留现场
#include <driver/spi_master.h>
#include <soc/spi_struct.h>

static const char* TAG_SYNC = "SpiSyncFlush";
static const char* kSlotNames[2] = {"#0", "#1"};  // name 未传时的兜底标识

SpiSyncFlush::Ctx SpiSyncFlush::s_ctxs[SpiSyncFlush::kMaxDisplays] = {};

// 复刻 esp_lvgl_port 的 lvgl_port_flush_io_ready_callback（ISR 上下文调
// lv_display_flush_ready，保持官方异步刷屏语义不变），额外 give 信号量供
// Flush 同步等待。不引入任何官方路径之外的行为，规避 LVGL 版本间
// 刷新协议差异（v2 曾在 flush_cb 内自调 flush_ready，实测导致
// wait_for_flushing 忙等死锁触发看门狗，见《日志.txt》）。
bool IRAM_ATTR SpiSyncFlush::OnTransDone(esp_lcd_panel_io_handle_t /*io*/,
                                         esp_lcd_panel_io_event_data_t* /*edata*/,
                                         void* user_ctx) {
    auto* ctx = static_cast<Ctx*>(user_ctx);
    ctx->isr_done_us = esp_timer_get_time();  // IRAM 常驻、只读系统计数器，可在中断里调用
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(ctx->done, &woken);
    ctx->diag_gives = ctx->diag_gives + 1;  // 只有中断写、任务读的 32 位计数
    lv_display_flush_ready(ctx->disp);  // 与官方 ISR 行为一致
    return woken == pdTRUE;
}

// 等待时间统计：只留最大值和 5 档直方图，随 10 s 的 diag 行打出，不增加日志条数。
// 另外按时间戳把等待拆成三段：
//   cmd    提交 → DMA 挂上总线：发 CASET/RASET/RAMWR，在 LVGL 任务里轮询等结果，任务被抢占就会变长；
//   isr    DMA 挂上总线 → 完成回调：纯 DMA 传输 + 中断响应，与任务调度无关；
//   resume 完成回调 → LVGL 任务恢复：任务什么时候才排到 CPU。
// 实测对话时 3%~4% 的块要等 10~55 ms；三段分开后才能判断慢的是任务调度（cmd/resume 大）
// 还是 DMA 或中断（isr 大）。
void SpiSyncFlush::RecordWait(Ctx* ctx, uint32_t wait_ms) {
    if (wait_ms > ctx->diag_max_wait_ms) {
        ctx->diag_max_wait_ms = wait_ms;
    }
    int bucket = 4;
    if (wait_ms < 2) {
        bucket = 0;
    } else if (wait_ms < 10) {
        bucket = 1;
    } else if (wait_ms < 100) {
        bucket = 2;
    } else if (wait_ms < 1000) {
        bucket = 3;
    }
    ctx->diag_wait_hist[bucket]++;

    int64_t cmd_delta_us = ctx->queued_us - ctx->submit_us;
    int64_t isr_delta_us = ctx->isr_done_us - ctx->queued_us;
    int64_t resume_delta_us = esp_timer_get_time() - ctx->isr_done_us;
    if (cmd_delta_us < 0) {
        cmd_delta_us = 0;
    }
    if (isr_delta_us < 0) {
        isr_delta_us = 0;
    }
    if (resume_delta_us < 0) {
        resume_delta_us = 0;
    }
    const uint32_t cmd_ms = static_cast<uint32_t>(cmd_delta_us / 1000);
    const uint32_t isr_ms = static_cast<uint32_t>(isr_delta_us / 1000);
    const uint32_t resume_ms = static_cast<uint32_t>(resume_delta_us / 1000);
    if (cmd_ms > ctx->diag_max_cmd_ms) {
        ctx->diag_max_cmd_ms = cmd_ms;
    }
    if (cmd_ms >= 10) {
        ctx->diag_cmd_ge10ms++;
    }
    if (isr_ms > ctx->diag_max_isr_ms) {
        ctx->diag_max_isr_ms = isr_ms;
    }
    if (isr_ms >= 10) {
        ctx->diag_isr_ge10ms++;
    }
    if (resume_ms > ctx->diag_max_resume_ms) {
        ctx->diag_max_resume_ms = resume_ms;
    }
}

void SpiSyncFlush::Flush(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map) {
    Ctx* ctx = nullptr;
    for (auto& c : s_ctxs) {
        if (c.installed && c.disp == disp) {
            ctx = &c;
            break;
        }
    }
    if (ctx == nullptr) {  // 不可能：Install 先于本回调注册生效；防御性兜底
        return;
    }

    // 清掉可能残留的信号量（例如上一轮 take 超时后迟到的 give、或驱动在下次
    // tx 时重复投递完成事件），防止旧 give 让本次 take 提前返回
    while (xSemaphoreTake(ctx->done, 0) == pdTRUE) {
    }

    // 原始回调（esp_lvgl_port 的 flush）：swap_bytes/旋转/坐标端点(+1) 全部沿用
    // 官方实现，内部 esp_lcd_panel_draw_bitmap 把本块事务挂上总线（异步）
    ctx->submit_us = esp_timer_get_time();  // 提交时刻
    ctx->orig_flush(disp, area, px_map);
    ctx->queued_us = esp_timer_get_time();  // 命令已发完，本块 DMA 已挂上总线

    // v3 唯一的新增行为：等本块 DMA 真正完成才返回。此后共享 SPI 总线上不再有
    // 本屏的在途事务，另一块屏的 CASET/RASET 轮询事务不会与本屏 DMA 交错。
    // flush_ready 不在这里调——由 OnTransDone 按官方时序（ISR）调。
    //
    // 两级超时（正常块 <2ms）：
    //
    // 1) 超过 kSoftTimeoutMs 还没完成：只告警，继续等。
    //    旧实现在这里直接 flush_ready 返回，有两个后果：
    //    a. 传输只是慢（例如 flash 擦写期间中断被推迟）：迟到的完成事件会落到
    //       下一块头上——esp_lcd 发下一笔事务前会先回收本笔，本笔的 ISR 此时
    //       give 信号量，下一块的 take 立刻被满足，于是下一块在 DMA 仍在途时
    //       就返回，两屏事务重新可以交错，同步 flush 实际退化成异步。
    //    b. 完成事件真的丢了：esp_lcd 发下一笔事务前用 portMAX_DELAY 回收在途
    //       事务（esp_lcd_panel_io_spi.c 的 tx_param/tx_color），LVGL 任务会
    //       持着 LVGL 锁永久阻塞，约 30s 后由 DisplayLockGuard 在别的任务里
    //       abort，日志指向的不是真正的卡死点。
    //    继续等可以让 a 自然收敛：迟到的完成由本块自己消费，不会错位。
    //
    // 2) 累计超过 kHardTimeoutMs 仍未完成：判定完成事件已丢失。此时继续往下走
    //    必然进入 b 的永久阻塞，所以在这里直接终止并重启——结果与原来相同
    //    （重启），但少冻结约 28 秒，且复位日志落在真正的故障点上。
    //
    // flush_ready 不需要在这里补调：只要完成事件到达，OnTransDone 已经调过。
    const uint32_t wait_start_ms = esp_log_timestamp();
    if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(kSoftTimeoutMs)) == pdTRUE) {
        ctx->diag_flushes++;  // 本块 DMA 真正完成才算一次发送
        RecordWait(ctx, esp_log_timestamp() - wait_start_ms);
    } else {
        ctx->diag_timeouts++;
        ESP_LOGW(TAG_SYNC, "flush wait timeout, area (%d;%d)-(%d;%d), keep waiting", area->x1,
                 area->y1, area->x2, area->y2);
        if (xSemaphoreTake(ctx->done, pdMS_TO_TICKS(kHardTimeoutMs - kSoftTimeoutMs)) == pdTRUE) {
            ctx->diag_late++;
            ctx->diag_flushes++;
            RecordWait(ctx, esp_log_timestamp() - wait_start_ms);
            // 慢在哪一段直接分开报：cmd / isr 大指向发命令、DMA、中断；resume 大指向任务调度
            const int64_t cmd_us = ctx->queued_us - ctx->submit_us;
            const int64_t isr_us = ctx->isr_done_us - ctx->queued_us;
            const int64_t resume_us = esp_timer_get_time() - ctx->isr_done_us;
            ESP_LOGW(TAG_SYNC,
                     "[%s] late flush completion after %u ms (late=%u, cmd %u + dma/isr %u + resume %u ms)",
                     ctx->name != nullptr ? ctx->name : "?",
                     (unsigned)(esp_log_timestamp() - wait_start_ms), (unsigned)ctx->diag_late,
                     (unsigned)(cmd_us > 0 ? cmd_us / 1000 : 0), (unsigned)(isr_us > 0 ? isr_us / 1000 : 0),
                     (unsigned)(resume_us > 0 ? resume_us / 1000 : 0));
        } else {
            // 复位前抓现场，三种结果指向不同的方向：
            //  trans_result=ESP_OK        驱动层已有完成的事务，只是完成回调没把信号量送到（回调链路）；
            //  ESP_ERR_TIMEOUT 且 int_raw 的 trans_done 位为 1
            //                             传输结束了但中断没被响应（中断被关 / 所在核被占）；
            //  ESP_ERR_TIMEOUT 且 trans_done 位为 0
            //                             传输没发完或没启动（总线 / DMA / 屏幕时序）。
            // 寄存器原值一并打出，事后按《ESP32-S3 技术参考手册》SPI 章节逐位解读。
            // isr_age 是距上一次完成回调过了多久：很小说明回调刚来过但没送到，很大说明这块的回调根本没来。
            spi_transaction_t* finished = nullptr;
            const esp_err_t trans_result = spi_device_get_trans_result(
                (spi_device_handle_t)ctx->io, &finished, 0);
            const int64_t isr_age_us = esp_timer_get_time() - ctx->isr_done_us;
            ESP_LOGE(TAG_SYNC,
                     "[%s] flush completion lost: no DMA done event in %u ms "
                     "(flushes=%u timeouts=%u late=%u), restarting. scene: trans_result=%s "
                     "trans_len=%d int_raw=0x%04x int_ena=0x%04x int_st=0x%04x cmd=0x%08x "
                     "dma_conf=0x%08x misc=0x%08x gives=%u task_core=%d isr_age_ms=%u",
                     ctx->name != nullptr ? ctx->name : "?", (unsigned)kHardTimeoutMs,
                     (unsigned)ctx->diag_flushes, (unsigned)ctx->diag_timeouts,
                     (unsigned)ctx->diag_late, esp_err_to_name(trans_result),
                     finished != nullptr ? (int)finished->length : -1,
                     (unsigned)GPSPI2.dma_int_raw.val, (unsigned)GPSPI2.dma_int_ena.val,
                     (unsigned)GPSPI2.dma_int_st.val, (unsigned)GPSPI2.cmd.val,
                     (unsigned)GPSPI2.dma_conf.val, (unsigned)GPSPI2.misc.val,
                     (unsigned)ctx->diag_gives, (int)xPortGetCoreID(),
                     (unsigned)(isr_age_us > 0 ? isr_age_us / 1000 : 0));
            esp_system_abort("SpiSyncFlush: DMA completion lost");
        }
    }
    // 诊断打点：若眼睛"变黑"期间该行仍周期性输出且 flushes 持续递增，即证明
    // LVGL/SPI 软件链路仍在向面板发送帧——黑屏原因在面板/硬件层（如 WiFi 电流
    // 冲击导致面板进入异常关断态），而非软件停发。timeouts>0 则指向总线/DMA 层
    const uint32_t now_ms = esp_log_timestamp();
    if (now_ms - ctx->diag_last_ms >= kDiagPeriodMs) {
        ctx->diag_last_ms = now_ms;
        // wait_hist 依次是 <2 / 2~10 / 10~100 / 100~1000 / >1000 ms 的块数，开机以来累计。
        // cmd_* 是“提交 → DMA 挂上总线”，isr_* 是“DMA 挂上总线 → 完成回调”，
        // resume_* 是“完成回调 → LVGL 任务恢复”。
        ESP_LOGI(TAG_SYNC,
                 "diag[%s]: flushes=%u timeouts=%u late=%u max_wait_ms=%u wait_hist=%u/%u/%u/%u/%u gives=%u "
                 "cmd_max_ms=%u cmd_ge10ms=%u isr_max_ms=%u isr_ge10ms=%u resume_max_ms=%u",
                 ctx->name != nullptr ? ctx->name : "?", (unsigned)ctx->diag_flushes,
                 (unsigned)ctx->diag_timeouts, (unsigned)ctx->diag_late,
                 (unsigned)ctx->diag_max_wait_ms, (unsigned)ctx->diag_wait_hist[0],
                 (unsigned)ctx->diag_wait_hist[1], (unsigned)ctx->diag_wait_hist[2],
                 (unsigned)ctx->diag_wait_hist[3], (unsigned)ctx->diag_wait_hist[4],
                 (unsigned)ctx->diag_gives, (unsigned)ctx->diag_max_cmd_ms,
                 (unsigned)ctx->diag_cmd_ge10ms, (unsigned)ctx->diag_max_isr_ms,
                 (unsigned)ctx->diag_isr_ge10ms, (unsigned)ctx->diag_max_resume_ms);
    }
}

void SpiSyncFlush::Install(lv_display_t* disp, esp_lcd_panel_handle_t panel,
                           esp_lcd_panel_io_handle_t io, const char* name) {
    if (disp == nullptr || io == nullptr) {
        ESP_LOGE(TAG_SYNC, "Install: null arg (disp=%p io=%p)", disp, io);
        return;
    }
    for (auto& c : s_ctxs) {
        if (c.installed && c.disp == disp) {
            return;  // 幂等
        }
    }
    Ctx* ctx = nullptr;
    for (auto& c : s_ctxs) {
        if (!c.installed) {
            ctx = &c;
            break;
        }
    }
    if (ctx == nullptr) {
        ESP_LOGE(TAG_SYNC, "ctx table full (%d)", kMaxDisplays);
        return;
    }

    // 取 esp_lvgl_port 装好的原始 flush 回调。为空说明当前 flush 架构与
    // 本封装假设不符，放弃接管以免黑屏
    lv_display_flush_cb_t orig = disp->flush_cb;
    if (orig == nullptr) {
        ESP_LOGE(TAG_SYNC, "no orig flush_cb, keep async flush (crash risk!)");
        return;
    }

    ctx->disp = disp;
    ctx->panel = panel;
    ctx->io = io;
    ctx->orig_flush = orig;
    ctx->name = (name != nullptr) ? name : kSlotNames[ctx - s_ctxs];
    ctx->diag_last_ms = esp_log_timestamp();  // 首个打点在安装 10s 后出现
    ctx->done = xSemaphoreCreateBinary();
    if (ctx->done == nullptr) {
        ESP_LOGE(TAG_SYNC, "semaphore create failed");
        ctx->disp = nullptr;
        ctx->orig_flush = nullptr;
        return;
    }

    // 接管 esp_lcd 完成回调：官方"ISR 直调 flush_ready"行为原样保留，仅追加
    // 信号量。预期日志会有一条 "was already set and now it was overwritten" 告警，
    // 属正常现象
    esp_lcd_panel_io_callbacks_t cbs = {};
    cbs.on_color_trans_done = &SpiSyncFlush::OnTransDone;
    esp_err_t err = esp_lcd_panel_io_register_event_callbacks(io, &cbs, ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG_SYNC, "register io callbacks failed: %s (queue_size 需 >0)", esp_err_to_name(err));
        vSemaphoreDelete(ctx->done);
        ctx->done = nullptr;
        ctx->disp = nullptr;
        ctx->orig_flush = nullptr;
        return;
    }

    // 最后一步才包装 flush_cb 并置位：此后本屏每块刷屏都以"传输完成才返回"
    // 方式进行
    lv_display_set_flush_cb(disp, &SpiSyncFlush::Flush);
    ctx->installed = true;
    // core 是安装时任务所在的核。总线和中断若是在同一个任务里更早初始化的，
    // SPI2 中断也就分配在这个核上（定位测试 T3 的对照项）
    ESP_LOGI(TAG_SYNC, "sync flush installed: name=%s disp=%p io=%p core=%d", ctx->name, disp, io,
             (int)xPortGetCoreID());
}
