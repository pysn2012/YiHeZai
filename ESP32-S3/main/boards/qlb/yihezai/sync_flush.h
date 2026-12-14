#ifndef SYNC_FLUSH_H
#define SYNC_FLUSH_H

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <lvgl.h>

class SpiSyncFlush {
public:
    // 幂等，可对主/副屏各调一次。须在该屏产生任何失效（刷屏）之前安装。
    // name 仅用于诊断日志标识（如 "main" / "secondary"），传 nullptr 则按槽位号显示。
    static void Install(lv_display_t* disp, esp_lcd_panel_handle_t panel,
                        esp_lcd_panel_io_handle_t io, const char* name = nullptr);

private:
    static constexpr int kMaxDisplays = 2;  // 本板双眼
    static constexpr uint32_t kDiagPeriodMs = 10000;  // 诊断打点周期
    // 等待本块 DMA 完成的两级超时：超过 kSoftTimeoutMs 只告警并继续等；
    // 累计超过 kHardTimeoutMs 判定完成事件已丢失（见 Flush 内的说明）
    static constexpr uint32_t kSoftTimeoutMs = 100;
    static constexpr uint32_t kHardTimeoutMs = 2000;

    struct Ctx {
        lv_display_t* disp = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;  // 备查/日志用，实际绘制走原始回调
        esp_lcd_panel_io_handle_t io = nullptr;  // 完成事件丢失时用它查驱动层的事务结果
        SemaphoreHandle_t done = nullptr;        // ISR give / LVGL 任务 take
        lv_display_flush_cb_t orig_flush = nullptr;  // esp_lvgl_port 的原 flush 回调
        bool installed = false;
        // ---- 诊断打点（证明"变黑期间软件仍在向面板发送帧"）----
        const char* name = nullptr;      // Install 传入的标识
        uint32_t diag_flushes = 0;       // 累计完成 DMA 的刷屏次数
        uint32_t diag_timeouts = 0;      // 累计等待超时次数
        uint32_t diag_late = 0;          // 其中“迟到但最终完成”的次数
        uint32_t diag_last_ms = 0;       // 上次打点时刻（esp_log_timestamp）
        // ---- 每块从提交到 DMA 完成回调的等待时间（开机以来累计，随 diag 行打印）----
        uint32_t diag_max_wait_ms = 0;
        uint32_t diag_wait_hist[5] = {};  // <2 / 2~10 / 10~100 / 100~1000 / >1000 ms 的块数
        volatile uint32_t diag_gives = 0;  // 完成回调 give 的次数（中断里 +1），与 diag_flushes 对照
        // 等待再拆成三段，用来区分“任务被抢占”和“DMA/中断本身慢”：
        //   提交 → DMA 挂上总线（cmd：发 CASET/RASET/RAMWR，在 LVGL 任务里轮询等结果），
        //   DMA 挂上总线 → 完成回调（isr：纯 DMA 传输 + 中断响应），
        //   完成回调 → LVGL 任务恢复（resume）
        int64_t submit_us = 0;             // 仅 LVGL 任务写
        int64_t queued_us = 0;             // 仅 LVGL 任务写：orig_flush 返回（DMA 已挂上总线）的时刻
        volatile int64_t isr_done_us = 0;  // 仅中断写；任务在 take 成功之后才读，先后顺序由信号量保证
        uint32_t diag_max_cmd_ms = 0;      // “提交 → DMA 挂上总线”的最大值
        uint32_t diag_cmd_ge10ms = 0;      // 其中 >=10 ms 的块数
        uint32_t diag_max_isr_ms = 0;      // “DMA 挂上总线 → 完成回调”的最大值
        uint32_t diag_isr_ge10ms = 0;      // 其中 >=10 ms 的块数
        uint32_t diag_max_resume_ms = 0;   // “完成回调 → 任务恢复”的最大值
    };

    static Ctx s_ctxs[kMaxDisplays];

    static bool IRAM_ATTR OnTransDone(esp_lcd_panel_io_handle_t io,
                                      esp_lcd_panel_io_event_data_t* edata, void* user_ctx);
    static void Flush(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map);
    static void RecordWait(Ctx* ctx, uint32_t wait_ms);
};

#endif  // SYNC_FLUSH_H
