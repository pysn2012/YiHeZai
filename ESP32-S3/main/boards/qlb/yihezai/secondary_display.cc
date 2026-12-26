#include "secondary_display.h"

#include "assets/lang_config.h"
#include "config.h"
#include "sync_flush.h"

#include <esp_log.h>

static const char* TAG_SEC = "SecondaryDisplay";

// 与主屏同款正文字体（lcd_display.cc 的 BUILTIN_TEXT_FONT，本板展开即此字体），
// 符号实体在组件 78__xiaozhi-fonts 里全量编译，这里声明即可链接。
// 注意：该字体仅 531 稀疏字形，"正在初始化.../配网模式/待命"等状态词已验证有字形，
// 个别提示语缺字会显示空白——主屏完整 UI 兜底，副屏尽力镜像。
LV_FONT_DECLARE(font_noto_sans_basic_20_4);

// CMake EMBED_FILES 嵌入的开机默认眼（tools/gen_eyes.py 生成、gif_to_rgb565.py 预解码的
// RGB565 RLE，内容是 neutral 的右眼素材，开机时两屏共用）。
// 情绪切换后副屏优先换 <情绪>_left.rle，见 YiHezaiEyeDisplay::ApplyEmotionEyes。
extern const char right_eye_rle_start[] asm("_binary_right_eye_rle_start");
extern const char right_eye_rle_end[] asm("_binary_right_eye_rle_end");

SecondaryDisplay::SecondaryDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                                   int width, int height, bool mirror_x, bool mirror_y,
                                   bool swap_xy) {
    panel_io_ = panel_io;
    panel_ = panel;
    width_ = width;
    height_ = height;
    mirror_x_ = mirror_x;
    mirror_y_ = mirror_y;
    swap_xy_ = swap_xy;

    // lv_init() / lvgl_port_init() 已由主屏 SpiLcdDisplay 完成，这里禁止再调。
    // lv_display_create（lvgl_port_add_disp 内部）会把默认 display 改成本屏，
    // 记住之前的默认（=主屏），事后还原，确保 Application 后续 SetupUI 仍落在主屏。
    lv_display_t* prev_default = lv_display_get_default();

    // ⚠️ 关键：本构造函数执行时，主屏已 lvgl_port_add_disp，LVGL 后台刷新任务已在跑！
    // 所以这里【绝不能】再直接调 esp_lcd_panel_draw_bitmap / disp_on_off 等裸 SPI 操作——
    // 它们会和 LVGL 任务对主屏的刷新同时抢占共享 SPI2 总线，触发
    // spi_hal_setup_trans 的 assert (spi_ll_get_running_cmd(hw) == 0)，导致不断重启。
    // 底色铺底与 disp_on 已改在 YiHezai::InitializeDisplay 里、LVGL 任务启动之前完成。
    // 本构造函数只做 lvgl_port_add_disp（内部持全局锁，与刷新任务天然互斥）。

    // 字段顺序与 SpiLcdDisplay 构造（lcd_display.cc:144-170）一致。
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .control_handle = nullptr,
        // 双缓冲 20 行：渲染与 DMA 传输流水线化；行数不加，内部 DMA 内存要让给音频/WiFi
        .buffer_size = static_cast<uint32_t>(width_ * 20),
        .double_buffer = true,
        .trans_size = 0,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        .rotation =
            {
                .swap_xy = swap_xy,
                .mirror_x = mirror_x,
                .mirror_y = mirror_y,
            },
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags =
            {
                .buff_dma = 1,
                .buff_spiram = 0,
                .sw_rotate = 0,
                // 素材已预交换为屏端字节序，跳过刷屏前的 CPU 字节交换
                .swap_bytes = 0,
                .full_refresh = 0,
                .direct_mode = 0,
            },
    };

    display_ = lvgl_port_add_disp(&disp_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG_SEC, "lvgl_port_add_disp failed");
    } else {
        ESP_LOGI(TAG_SEC, "secondary display added @%p", display_);
    }

    lv_display_set_default(prev_default);  // 还原默认 display -> 主屏
}

bool SecondaryDisplay::Lock(int timeout_ms) {
    return lvgl_port_lock(timeout_ms);  // 与主屏共享全局递归锁
}

void SecondaryDisplay::Unlock() { lvgl_port_unlock(); }

void SecondaryDisplay::SetupUI() {
    DisplayLockGuard lock(this);
    // 先装同步 flush 再铺内容（幂等）：本屏与主屏共用 SPI2，异步 flush 下两屏的
    // DMA/轮询事务会在总线上交错（crash 根因，详见 sync_flush.h）
    SpiSyncFlush::Install(display_, panel_, panel_io_, "secondary");
    // 开机即眼（方案 A）：不再铺镜像文字 UI，直接进入左眼模式。mirror_status_/
    // mirror_chat_ 保持 nullptr，MirrorStatus/MirrorChatMessage 自行忽略；
    // 主屏 EnterEyeMode 对本屏的二次调用被闩锁幂等吸收。
    EnterEyeMode();
}

void SecondaryDisplay::MirrorStatus(const char* status) {
    if (eye_mode_ || mirror_status_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(this);
    lv_label_set_text(mirror_status_, status ? status : "");
}

void SecondaryDisplay::MirrorChatMessage(const char* content) {
    if (eye_mode_ || mirror_chat_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(this);
    lv_label_set_text(mirror_chat_, content ? content : "");
}

void SecondaryDisplay::ApplyEyeGif(const void* data, size_t size) {
    if (!eye_mode_ || data == nullptr) {
        return;  // 仅眼睛模式下可切；素材指针由主屏查 assets 分区后传入
    }
    DisplayLockGuard lock(this);
    lv_display_t* prev = lv_display_get_default();
    lv_display_set_default(display_);  // 临时切默认，让眼睛对象命中本屏
    lv_obj_t* scr = lv_display_get_screen_active(display_);
    eye_gif_.Build(scr, data, size);
    eye_gif_.Start();
    lv_display_set_default(prev);  // 还原 -> 主屏
}

void SecondaryDisplay::EnterEyeMode() {
    DisplayLockGuard lock(this);
    if (eye_mode_) {
        return;
    }
    eye_mode_ = true;  // 一次性闩锁，先置位防重入
    lv_display_t* prev = lv_display_get_default();
    lv_display_set_default(display_);  // 临时切默认，让眼睛对象命中本屏
    lv_obj_t* scr = lv_display_get_screen_active(display_);
    // 删掉镜像控件（不再回退到 UI 阶段）
    if (mirror_status_ != nullptr) {
        lv_obj_del(mirror_status_);
        mirror_status_ = nullptr;
    }
    if (mirror_chat_ != nullptr) {
        lv_obj_del(mirror_chat_);
        mirror_chat_ = nullptr;
    }
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x101010), 0);  // GIF 加载失败时的兜底底色
    eye_gif_.Build(scr, right_eye_rle_start, right_eye_rle_end - right_eye_rle_start);
    eye_gif_.Start();
    lv_display_set_default(prev);  // 还原 -> 主屏
}

void SecondaryDisplay::RevivePanel() {
    if (panel_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(this);  // 与 LVGL 刷新任务串行，独占总线后再动面板
    ESP_LOGW(TAG_SEC, "reviving secondary panel (re-init registers, no hw reset)");
    // 绝不能调 esp_lcd_panel_reset()：RST(GPIO18) 与主屏共享，会把另一只眼一起带走。
    // esp_lcd_panel_init() 只重发寄存器初始化表（含 SLPOUT），足以把被杂散
    // DISPOFF/SLPIN 或内部复位（GC9A01 复位默认 sleep + display off）的面板拉回来。
    esp_lcd_panel_init(panel_);
    // init 表会覆盖 MADCTL/INV 等寄存器，按构造参数原样重发属性
    esp_lcd_panel_invert_color(panel_, DISPLAY_INVERT_COLOR);
    esp_lcd_panel_swap_xy(panel_, swap_xy_);
    esp_lcd_panel_mirror(panel_, mirror_x_, mirror_y_);
    esp_lcd_panel_disp_on_off(panel_, true);
    if (display_ != nullptr) {
        lv_obj_invalidate(lv_display_get_screen_active(display_));  // 触发整屏重绘
    }
}

SecondaryDisplay::~SecondaryDisplay() {
    if (Lock(1000)) {
        eye_gif_.Stop();  // 先停动画并释放解码器，避免回调命中即将被删除的对象
        if (display_ != nullptr) {
            // lv_display_delete 连带删除本 display 的 screen 及其子对象（眼睛对象）
            lv_display_delete(display_);
            display_ = nullptr;
        }
        Unlock();
    }
    if (panel_ != nullptr) {
        esp_lcd_panel_del(panel_);
        panel_ = nullptr;
    }
    if (panel_io_ != nullptr) {
        esp_lcd_panel_io_del(panel_io_);
        panel_io_ = nullptr;
    }
    // 禁止调用 lvgl_port_deinit()：会拆掉全局 port，连带杀掉主屏与 LVGL 后台任务
}
