#ifndef SECONDARY_DISPLAY_H
#define SECONDARY_DISPLAY_H

#include "eye_gif.h"
#include "lvgl_display.h"

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lvgl_port.h>
#include <lvgl.h>

/**
 * 副屏（左眼）显示类。
 *
 * 主屏（右眼）由 SpiLcdDisplay 负责唯一的 lv_init + lvgl_port_init；本类只在主屏
 * 初始化完成后，手动调用 lvgl_port_add_disp 把第二块 GC9A01 挂到全局 port，拿到
 * 独立的 lv_display_t。两块屏各自独立 screen、独立内容，esp_lvgl_port 后台任务
 * 自动轮流刷新。
 *
 * 注意：
 *  - 绝不能 new SpiLcdDisplay 两次（会二次 lvgl_port_init，破坏全局 ctx 并起第二个
 *    LVGL 任务）。
 *  - lv_display_create 会把默认 display 改成本屏，构造与 SetupUI 内都做了
 *    save/restore，保证 Application 的 lv_screen_active() 仍命中主屏。
 *  - 副屏不接入 Application 框架，作为板子私有成员持有；开机即眼（方案 A）：SetupUI
 *    直接铺左眼动画，情绪切换时由主屏转发素材（ApplyEyeGif）；Mirror* 接口保留但不再使用。
 */
class SecondaryDisplay : public LvglDisplay {
public:
    // 调用方已对 panel 完成 reset/init/invert/mirror/disp_on；本类只把它挂到全局 port
    SecondaryDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width,
                     int height, bool mirror_x, bool mirror_y, bool swap_xy);
    ~SecondaryDisplay() override;

    void SetupUI() override;  // 在自己的 screen 上铺镜像 UI（阶段一）

    // 阶段一（启动/配网/激活）：镜像主屏的关键信息，由主屏 YiHezaiEyeDisplay 转发调用
    void MirrorStatus(const char* status);
    void MirrorChatMessage(const char* content);

    // 阶段二（首次进入待命，由主屏 EnterEyeMode 带动）：删镜像控件、铺左眼 GIF（永久）
    void EnterEyeMode();

    // 情绪切换：换播给定 .rle 素材（来自 assets 分区，由主屏 SetEmotion 查表后转发）。
    // 内部 Build（先 Stop 再重建画布/img_）+ Start，与主屏共用公共时间线保持双眼同步。
    void ApplyEyeGif(const void* data, size_t size);

    // 把面板从"无声无息变黑"中拉回：重发初始化序列 + 属性 + DISPON 并整屏重绘。
    // 用于面板被杂散 DISPOFF/SLPIN 或电源毛刺内部复位后的人工/自愈恢复。
    void RevivePanel();

    // 基类这些方法会访问未创建的状态栏/通知控件（nullptr），副屏用不到，置为 no-op
    void ShowNotification(const char*, int) override {}
    void ShowNotification(const std::string&, int) override {}
    void SetStatus(const char*) override {}
    void UpdateStatusBar(bool) override {}
    void SetPowerSaveMode(bool) override {}

protected:
    bool Lock(int timeout_ms = 0) override;
    void Unlock() override;

private:
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    // RevivePanel 重发 MADCTL 相关属性时需要与构造时一致
    bool mirror_x_ = false;
    bool mirror_y_ = false;
    bool swap_xy_ = false;
    // 阶段一镜像 UI 的两个文本控件（EnterEyeMode 时删除并置空）
    lv_obj_t* mirror_status_ = nullptr;  // 顶部：状态文本（正在初始化.../配网模式）
    lv_obj_t* mirror_chat_ = nullptr;    // 底部：提示语（配网热点+网址等）
    bool eye_mode_ = false;              // 一次性闩锁：进入眼睛模式后不再回退
    EyeGif eye_gif_;
};

#endif  // SECONDARY_DISPLAY_H
