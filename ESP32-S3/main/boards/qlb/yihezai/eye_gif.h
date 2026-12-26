#ifndef EYE_GIF_H
#define EYE_GIF_H

#include <lvgl.h>

#include <cstddef>
#include <cstdint>
#include <string>

/**
 * 整屏眼睛动画播放器（PC 预解码方案，文件名沿用 eye_gif）。
 *
 * 素材由 tools/gif_to_rgb565.py 在 PC 端离线转换：GIF 逐帧合成 -> RGB565 ->
 * RLE 游程编码 + 帧延时表，打包成 .rle 文件由 CMake EMBED_FILES 嵌入 flash。
 * 播放时每帧只需 RLE 解码（展开游程到画布，memcpy 级开销）到 PSRAM 画布，
 * LVGL 以原生 RGB565 直接 blit——彻底省掉运行时 LZW 解码与 ARGB8888->RGB565
 * 全屏颜色转换，这正是此前帧率上不去的主因。
 * 像素数据为屏端字节序（大端，PC 端预交换），屏配置 swap_bytes=0，
 * 刷屏时无需再做 CPU 字节交换。
 *
 * .rle 文件格式（全小端，详见 tools/gif_to_rgb565.py 文件头注释）：
 *   "REYE" | u16 ver | u16 w | u16 h | u16 frame_count
 *   | u32 frame_offset[frame_count] | u16 frame_delay_ms[frame_count] | RLE 数据
 *   RLE 块 = <u16 像素值, u16 游程> 序列，解满 w*h 像素即一帧。
 *
 * 调度模型：全部 EyeGif 实例共用【一个】帧定时器（类内静态注册表）与【一条】
 * 公共时间线（s_timeline_t0，注册表由空变非空时锚定）。每轮 Tick 用墙钟对公共
 * 时间线取模得到相位，直接定位目标帧——两眼无论启动先后、卡顿还是追帧，同一
 * 墙钟必得同一相位，双眼同步由构造保证（v3 之前各眼按自己的 Start 时刻锚定
 * due_，左右眼 SetupUI 相差数百毫秒，存在永久相位差，此即"眼睛状态不正确"）。
 * 换素材（情绪切换）时另一只眼仍在线、注册表不会变空，时间线不会自动重锚，
 * 新动画会落在 (now - t0) % 新循环长度 的相位上；所以切换前要调 RebaseTimeline()，
 * 让新动画从第 0 帧播起。
 * RLE 帧可随机访问，只解码目标帧，跳过的帧不产生解码开销。
 *
 * 线程模型与 esp_lvgl_port 一致：Build/Stop 需持 LVGL 锁（各 Display 的
 * SetupUI / 析构已持锁）；帧定时器在 LVGL 后台任务内驱动，注册表仅该任务访问。
 */
class EyeGif {
public:
    EyeGif() = default;
    ~EyeGif();  // 正常路径持有者已在锁内调过 Stop，这里兜底幂等清理

    // 解析嵌入的 .rle 素材并显示第 0 帧；失败仅打日志，屏幕留底色。
    void Build(lv_obj_t* parent, const void* data, size_t size);

    // 循环播放（按素材内每帧延时推进）。注册到共享帧定时器。
    void Start();

    // 停止播放并释放画布、注销共享定时器注册（需持 LVGL 锁）。之后可重新 Build。
    // img_/overlay_ 挂在屏的 screen 下随 display 销毁，这里不手动 del。
    void Stop();

    // 把公共时间线原点移到当前时刻（需持 LVGL 锁）：之后 Start 的动画从第 0 帧播起。
    // 情绪切换时在两眼换新素材之前调用，见类注释的调度模型。
    static void RebaseTimeline();

    // 调试覆盖层：写入状态文本（如当前情绪），与实测 FPS 一起显示在屏顶部。
    // 只暂存字符串，随 1s 的 FPS 定时器一并刷新；需在持有 LVGL 锁时调用。
    void SetStatusText(const std::string& status);

private:
    // ---- 共享帧定时器（全实例一个，20ms 节拍；帧间隔下限见 config.h）----
    static constexpr int kMaxEyes = 4;  // 注册表容量（双眼板实际用 2）
    static EyeGif* s_eyes[kMaxEyes];    // 已注册实例，nullptr 为空槽
    static lv_timer_t* s_frame_timer;   // 唯一帧定时器，注册表空时 pause
    static uint32_t s_timeline_t0;      // 公共时间线原点，注册表由空变非空时锚定
    static void SharedTimerCb(lv_timer_t* timer);
    void RegisterShared();    // Start 时挂入注册表（幂等），必要时建/resume 定时器
    void UnregisterShared();  // Stop 时摘除，注册表空则 pause 定时器

    static void FpsTimerCb(lv_timer_t* timer);  // 1s 节拍，刷新 FPS 叠加层
    void Tick();  // 按公共时间线相位定位目标帧并解码（仅共享定时器回调调用）

    // 解码第 index 帧到后台画布，逐行与前台比对：拷贝并仅失效变化的行带。
    // 眼睛动画相邻帧大部分行不变，blit 与 SPI 流量随变化比例缩减。
    bool DecodeFrame(uint16_t index);
    uint32_t DelayOf(uint16_t index) const;  // 读帧延时表（非对齐容忍）

    // 素材视图（指向嵌入 flash 的 .rle，Build 时校验）
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    uint16_t width_ = 0;
    uint16_t height_ = 0;
    uint16_t frame_count_ = 0;  // 素材总帧数
    const uint32_t* frame_offsets_ = nullptr;
    const uint16_t* frame_delays_ = nullptr;

    // 播放状态（仅 LVGL 任务访问）
    uint16_t frame_index_ = 0;
    uint32_t due_ = 0;  // 当前帧窗口结束的绝对时刻（lv_tick；差值比较对回绕安全）
    bool playing_ = false;
    uint16_t logged_fail_index_ = 0xFFFF;  // 已打印过解码失败的帧号（去重，避免刷屏）

    uint16_t* canvas_ = nullptr;       // 前台画布（dsc_ 指向），PSRAM
    uint16_t* canvas_back_ = nullptr;  // 后台画布：解码 + 行比对，PSRAM
    lv_image_dsc_t dsc_ = {};          // 描述 canvas_，cf=RGB565
    lv_obj_t* img_ = nullptr;
    lv_obj_t* overlay_ = nullptr;  // 顶部调试标签（FPS + 状态文本）
    lv_timer_t* fps_timer_ = nullptr;
    uint32_t fps_frames_ = 0;  // 两次节拍之间播放的帧数
    std::string status_;
};

#endif  // EYE_GIF_H
