#include <esp_log.h>
#include <esp_err.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"
#include "board.h"
#include "display.h"

#define TAG "main"

extern "C" void app_main(void)
{
    // Initialize NVS flash for WiFi configuration
    // (display-only 模式也依赖 NVS：背光亮度恢复、上次复位原因等)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash to fix corruption");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

#if CONFIG_DISPLAY_ONLY_TEST
    // 双目显示隔离测试模式：
    // 1. 板构造内完成 SPI 初始化、双屏创建、副屏 SetupUI，esp_lvgl_port 随之
    //    启动 taskLVGL（双眼 GIF 均由 lv_timer 驱动，在 LVGL 任务内自转）。
    // 2. 主屏 UI 铺设原本由 Application::Initialize 触发，这里手动执行
    //    （内含 SpiSyncFlush::Install 同步刷屏接管）。
    // 3. 不启动：音频服务、WiFi/协议、MCP、按键、UART 机器人协议、主事件循环。
    auto& board = Board::GetInstance();
    board.GetDisplay()->SetupUI();
    ESP_LOGI(TAG, "display-only test mode: LVGL runs standalone, app loop skipped");
    while (true) {
        vTaskDelay(portMAX_DELAY);
    }
#else
    // Initialize and run the application
    auto& app = Application::GetInstance();
    app.Initialize();
    app.Run();  // This function runs the main event loop and never returns
#endif
}
