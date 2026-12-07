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
        SemaphoreHandle_t done = nullptr;        // ISR give / LVGL 任务 take
        lv_display_flush_cb_t orig_flush = nullptr;  // esp_lvgl_port 的原 flush 回调
        bool installed = false;
        // ---- 诊断打点（证明"变黑期间软件仍在向面板发送帧"）----
        const char* name = nullptr;      // Install 传入的标识
        uint32_t diag_flushes = 0;       // 累计完成 DMA 的刷屏次数
        uint32_t diag_timeouts = 0;      // 累计等待超时次数
        uint32_t diag_late = 0;          // 其中“迟到但最终完成”的次数
        uint32_t diag_last_ms = 0;       // 上次打点时刻（esp_log_timestamp）
    };

    static Ctx s_ctxs[kMaxDisplays];

    static bool IRAM_ATTR OnTransDone(esp_lcd_panel_io_handle_t io,
                                      esp_lcd_panel_io_event_data_t* edata, void* user_ctx);
    static void Flush(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map);
};

#endif  // SYNC_FLUSH_H
