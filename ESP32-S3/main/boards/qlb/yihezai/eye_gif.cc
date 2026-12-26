#include "eye_gif.h"

#include "config.h"

#include <esp_heap_caps.h>
#include <esp_log.h>

#include <cstring>

static const char* TAG_EYE_GIF = "EyeGif";

namespace {
constexpr uint16_t kRleVersion = 1;
constexpr uint32_t kFrameTimerPeriodMs = 20;  // 共享定时器节拍；到期判断按墙钟，非节拍数。
                                               // 帧间隔下限 80ms(config.h)，20ms 节拍量化误差
                                               // 25%，与此前 10ms 节拍配 40ms 帧同级；回调次
                                               // 数减半，降低 taskLVGL 空转唤醒给 audio_afe 让路
}  // namespace

// ---- 共享帧定时器注册表（仅 LVGL 任务在持锁下访问）----
EyeGif* EyeGif::s_eyes[EyeGif::kMaxEyes] = {};
lv_timer_t* EyeGif::s_frame_timer = nullptr;
uint32_t EyeGif::s_timeline_t0 = 0;

EyeGif::~EyeGif() {
    // 正常路径持有者已在锁内调过 Stop（data_ 已清空），这里直接返回，不触碰
    // 共享注册表/lv_timer_pause（它们只允许 LVGL 任务在持锁下访问）。
    // 仅持有者漏调 Stop 时才兜底清理。
    if (data_ == nullptr) {
        return;
    }
    Stop();
}

void EyeGif::Build(lv_obj_t* parent, const void* data, size_t size) {
    Stop();  // 支持重复 Build：先清掉旧素材

    // 旧 img_/overlay_ 不归 Stop 管（单次生命周期里随 screen 销毁），但情绪切换会
    // 反复 Build，不删则每次泄漏一个全屏 image 对象。此处持锁调用，删除只标脏，
    // 实际重绘在 LVGL 任务里发生，那时新 img_ 与画布均已就绪，不会读悬垂指针。
    if (img_ != nullptr) {
        lv_obj_del(img_);
        img_ = nullptr;
    }
#if EYE_GIF_DEBUG_OVERLAY
    if (overlay_ != nullptr) {
        lv_obj_del(overlay_);
        overlay_ = nullptr;
    }
#endif

    // --- 解析 .rle 头（字段逐个 memcpy，容忍嵌入数据非对齐） ---
    auto* p = static_cast<const uint8_t*>(data);
    uint16_t version = 0;
    if (p == nullptr || size < 12 || memcmp(p, "REYE", 4) != 0) {
        ESP_LOGE(TAG_EYE_GIF, "bad rle header (%u bytes)", static_cast<unsigned>(size));
        return;
    }
    memcpy(&version, p + 4, 2);

    data_ = p;
    size_ = size;
    memcpy(&width_, p + 6, 2);
    memcpy(&height_, p + 8, 2);
    memcpy(&frame_count_, p + 10, 2);
    if (version != kRleVersion || width_ == 0 || height_ == 0 || frame_count_ == 0) {
        ESP_LOGE(TAG_EYE_GIF, "bad rle meta: ver=%u %ux%u frames=%u", version, width_, height_,
                 frame_count_);
        data_ = nullptr;
        return;
    }
    if (size < 12 + static_cast<size_t>(frame_count_) * 6) {
        ESP_LOGE(TAG_EYE_GIF, "rle too small: %u bytes for %u frames", static_cast<unsigned>(size),
                 frame_count_);
        data_ = nullptr;
        return;
    }
    frame_offsets_ = reinterpret_cast<const uint32_t*>(p + 12);
    frame_delays_ =
        reinterpret_cast<const uint16_t*>(p + 12 + static_cast<size_t>(frame_count_) * 4);

    // --- PSRAM 双画布（前台显示 + 后台解码比对，各 112.5KB） ---
    const size_t canvas_bytes = static_cast<size_t>(width_) * height_ * 2;
    canvas_ = static_cast<uint16_t*>(heap_caps_malloc(canvas_bytes, MALLOC_CAP_SPIRAM));
    canvas_back_ = static_cast<uint16_t*>(heap_caps_malloc(canvas_bytes, MALLOC_CAP_SPIRAM));
    if (canvas_ == nullptr || canvas_back_ == nullptr) {
        ESP_LOGE(TAG_EYE_GIF, "canvas alloc failed (%ux%u)", width_, height_);
        heap_caps_free(canvas_);
        heap_caps_free(canvas_back_);
        canvas_ = canvas_back_ = nullptr;
        data_ = nullptr;
        return;
    }

    memset(&dsc_, 0, sizeof(dsc_));
    dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc_.header.flags = LV_IMAGE_FLAGS_MODIFIABLE;  // 数据每帧变化，禁止 LVGL 缓存解码结果
    dsc_.header.cf = LV_COLOR_FORMAT_RGB565;  // 与屏同格式，blit 无颜色转换（数据为屏端字节序）
    dsc_.header.w = width_;
    dsc_.header.h = height_;
    dsc_.header.stride = width_ * 2;
    dsc_.data = reinterpret_cast<const uint8_t*>(canvas_);
    dsc_.data_size = static_cast<uint32_t>(width_) * height_ * 2;

    img_ = lv_image_create(parent);
    lv_obj_set_pos(img_, 0, 0);  // 240x240 图铺满 240x240 圆屏

    frame_index_ = 0;
    if (!DecodeFrame(0)) {
        ESP_LOGE(TAG_EYE_GIF, "decode frame 0 failed");
        Stop();  // 统一清理（含 img_ 的 screen 子对象由屏负责，Stop 只清自己管理的）
        return;
    }
    lv_image_set_src(img_, &dsc_);  // 首帧已就位；src 赋值触发全屏首次绘制

#if EYE_GIF_DEBUG_OVERLAY
    // 调试覆盖层：顶部居中小标签，不透明黑底 + 白字，盖在眼睛动画上。
    // 注意：画布数据是 PC 预交换的屏端字节序（刷屏不再做 CPU 字节交换），LVGL
    // 原生渲染的像素会原样上屏——白色 0xFFFF/黑色 0x0000 字节交换不变，且不透明
    // 底色避免混合时把画布的大端像素当原生 RGB565 分解通道；抗锯齿边缘会有轻微色偏。
    overlay_ = lv_label_create(parent);
    lv_obj_set_style_text_font(overlay_, lv_font_get_default(), 0);
    lv_obj_set_style_text_color(overlay_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(overlay_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(overlay_, LV_OPA_COVER, 0);
    lv_label_set_text(overlay_, "FPS: --");
    lv_obj_align(overlay_, LV_ALIGN_TOP_MID, 0, 6);

    fps_timer_ = lv_timer_create(FpsTimerCb, 1000, this);
#endif  // EYE_GIF_DEBUG_OVERLAY
    // 覆盖层关闭时 overlay_/fps_timer_ 保持 nullptr，FpsTimerCb/Stop 已有空指针判断
    ESP_LOGI(TAG_EYE_GIF, "rle eye ready: %ux%u x %u frames", width_, height_, frame_count_);
}

void EyeGif::Start() {
    if (data_ == nullptr || img_ == nullptr) {
        return;
    }
    playing_ = true;
    due_ = lv_tick_get();  // 立即到期：首个 Tick 按公共时间线定位当前相位帧
    RegisterShared();
}

void EyeGif::RebaseTimeline() {
    // 仍在播旧素材的眼不受影响：它们的 due_ 是旧时间线上的绝对时刻，而换素材的一路
    // 在同一个持锁区里紧接着 Build + Start（due_ 置为立即到期），下一拍即按新原点定位。
    s_timeline_t0 = lv_tick_get();
}

void EyeGif::Stop() {
    UnregisterShared();
    if (fps_timer_ != nullptr) {
        lv_timer_delete(fps_timer_);
        fps_timer_ = nullptr;
    }
    playing_ = false;
    if (canvas_ != nullptr) {
        heap_caps_free(canvas_);
        canvas_ = nullptr;
    }
    if (canvas_back_ != nullptr) {
        heap_caps_free(canvas_back_);
        canvas_back_ = nullptr;
    }
    data_ = nullptr;
    frame_offsets_ = nullptr;
    frame_delays_ = nullptr;
}

void EyeGif::SetStatusText(const std::string& status) {
    status_ = status;  // 暂存，下一个 1s 节拍由 FpsTimerCb 渲染到 overlay_
}

bool EyeGif::DecodeFrame(uint16_t index) {
    if (data_ == nullptr || index >= frame_count_ || canvas_ == nullptr ||
        canvas_back_ == nullptr || img_ == nullptr) {
        return false;
    }
    uint32_t off = 0;
    memcpy(&off, frame_offsets_ + index, 4);  // 表项非对齐容忍
    if (off >= size_) {
        return false;
    }
    const uint8_t* q = data_ + off;
    const uint8_t* end = data_ + size_;
    uint16_t* dst = canvas_back_;
    uint16_t* dst_end = canvas_back_ + static_cast<size_t>(width_) * height_;
    while (dst < dst_end) {
        if (q + 4 > end) {
            return false;
        }
        uint16_t v = 0, run = 0;
        memcpy(&v, q, 2);
        memcpy(&run, q + 2, 2);
        q += 4;
        if (run == 0 || dst + run > dst_end) {
            return false;
        }
        // 游程展开：先补齐未 4 字节对齐的头部像素，中间按 u32 成对写入（存储次数
        // 减半，PSRAM 写带宽是解码的主要瓶颈之一），尾部补余。画布基址来自
        // heap_caps_malloc（>=4 对齐），dst 始终 2 字节对齐，头/尾各至多 1 个像素。
        uint16_t* run_end = dst + run;
        while (dst < run_end && (reinterpret_cast<uintptr_t>(dst) & 3) != 0) {
            *dst++ = v;
        }
        const uint32_t v2 = static_cast<uint32_t>(v) << 16 | v;
        uint32_t pairs = static_cast<uint32_t>(run_end - dst) / 2;
        auto* dst32 = reinterpret_cast<uint32_t*>(dst);
        while (pairs--) {
            *dst32++ = v2;
        }
        dst = reinterpret_cast<uint16_t*>(dst32);
        while (dst < run_end) {
            *dst++ = v;
        }
    }

    // 行级脏刷新：只把与前台不同的连续行带拷到前台并失效。
    // 坐标按 lv_image.c 的写法换算成绝对坐标，lv_obj_invalidate_area 会裁剪到 img。
    const size_t row_bytes = static_cast<size_t>(width_) * 2;
    const uint8_t* back = reinterpret_cast<const uint8_t*>(canvas_back_);
    uint8_t* front = reinterpret_cast<uint8_t*>(canvas_);
    // lv_obj_invalidate_area 用绝对坐标；img 铺满 (0,0) 起的整屏，用 lv_obj_get_coords
    // 取 obj 原点做平移（字段私有，不能直接读 coords）。原点在整帧解码期间不变，取一次。
    lv_area_t obj_pos = {};
    lv_obj_get_coords(img_, &obj_pos);
    int y = 0;
    while (y < height_) {
        if (memcmp(front + y * row_bytes, back + y * row_bytes, row_bytes) == 0) {
            y++;
            continue;
        }
        int y2 = y;
        while (y2 < height_ &&
               memcmp(front + y2 * row_bytes, back + y2 * row_bytes, row_bytes) != 0) {
            y2++;
        }
        memcpy(front + y * row_bytes, back + y * row_bytes,
               static_cast<size_t>(y2 - y) * row_bytes);
        lv_area_t a = {obj_pos.x1, obj_pos.y1 + y, obj_pos.x1 + static_cast<int32_t>(width_) - 1,
                       obj_pos.y1 + y2 - 1};
        lv_obj_invalidate_area(img_, &a);
        y = y2;
    }
    return true;
}

void EyeGif::RegisterShared() {
    bool was_empty = true;
    for (auto* eye : s_eyes) {
        if (eye != nullptr) {
            was_empty = false;
            break;
        }
    }
    // 幂等：已在注册表则只确保定时器在跑
    bool registered = false;
    for (auto* eye : s_eyes) {
        if (eye == this) {
            registered = true;
        }
    }
    if (!registered) {
        for (auto*& slot : s_eyes) {
            if (slot == nullptr) {
                slot = this;
                registered = true;
                break;
            }
        }
    }
    if (!registered) {
        ESP_LOGE(TAG_EYE_GIF, "eye registry full (%d), this eye not driven", kMaxEyes);
        playing_ = false;
        return;
    }
    if (was_empty) {
        // 注册表从空变非空：锚定新的公共时间线。后加入的眼对齐到同一相位基准，
        // 双眼同步由此保证（各眼不再按自己的 Start 时刻独立锚定）
        s_timeline_t0 = lv_tick_get();
    }
    if (s_frame_timer == nullptr) {
        s_frame_timer = lv_timer_create(SharedTimerCb, kFrameTimerPeriodMs, nullptr);
    } else {
        lv_timer_resume(s_frame_timer);  // 可能因注册表清空而被 pause 过
    }
}

void EyeGif::UnregisterShared() {
    for (auto*& slot : s_eyes) {
        if (slot == this) {
            slot = nullptr;
        }
    }
    bool empty = true;
    for (auto* eye : s_eyes) {
        if (eye != nullptr) {
            empty = false;
            break;
        }
    }
    // 只 pause 不删除：避免在共享回调内删自身的边界，重新 Start 时可复用
    if (empty && s_frame_timer != nullptr) {
        lv_timer_pause(s_frame_timer);
    }
}

void EyeGif::SharedTimerCb(lv_timer_t* /*timer*/) {
    for (auto* eye : s_eyes) {
        if (eye != nullptr) {
            eye->Tick();  // 同一轮 handler 内推进所有眼，节拍一致
        }
    }
}

uint32_t EyeGif::DelayOf(uint16_t index) const {
    uint16_t delay = 0;
    memcpy(&delay, frame_delays_ + index, 2);  // 表项非对齐容忍
    // 帧间隔下限托底 = 帧率上限：素材中的快帧被拉长（慢帧原样），整体降帧省 CPU
    return delay < EYE_GIF_MIN_FRAME_INTERVAL_MS ? EYE_GIF_MIN_FRAME_INTERVAL_MS : delay;
}

void EyeGif::Tick() {
    if (!playing_ || frame_delays_ == nullptr) {
        return;
    }
    const uint32_t now = lv_tick_get();
    if (static_cast<int32_t>(now - due_) < 0) {
        return;  // 当前帧窗口未结束（快速路径）
    }
    // 公共时间线相位推进：所有眼共用 s_timeline_t0，同一墙钟必得同一相位，双眼
    // 同步由构造保证（此前各眼按自己 Start 时刻锚定 due_ 且卡顿后各自重锚，
    // 双眼存在永久/随机相位差，即 v3 实测"眼睛状态不正确"）。RLE 帧可随机访问，
    // 直接定位目标帧，跳过的帧不产生解码开销——回调迟到表现为跳帧而非慢动作。
    uint32_t total = 0;
    for (uint16_t i = 0; i < frame_count_; i++) {
        total += DelayOf(i);
    }
    const uint32_t elapsed = now - s_timeline_t0;  // u32 减法对 lv_tick 回绕安全
    const uint32_t phase = elapsed % total;        // total >= 80ms（帧数>=1 且有下限托底）

    uint16_t target = static_cast<uint16_t>(frame_count_ - 1);
    uint32_t window_start = 0;
    for (uint16_t i = 0; i < frame_count_; i++) {
        const uint32_t d = DelayOf(i);
        if (phase < window_start + d) {
            target = i;
            break;
        }
        window_start += d;
    }
    // 本帧窗口结束的绝对时刻（elapsed - phase = 已完成的整环时长），供快速路径判期
    due_ = s_timeline_t0 + (elapsed - phase) + window_start + DelayOf(target);

    if (target == frame_index_) {
        return;  // 相位仍在当前帧窗口内（例如 Tick 被延迟触发）
    }
    frame_index_ = target;
    if (!DecodeFrame(frame_index_)) {
        // 坏帧不再永久停播（v3 实测"左眼跑一段时间后不显示"即疑为此路径：素材中
        // 个别帧数据异常，旧实现 playing_=false 后该眼永久冻结）。跳过该帧窗口，
        // 屏幕保持上一帧，下一窗口按公共相位继续。错误按帧号去重打印，便于定位
        // 素材中的坏帧位置。
        if (logged_fail_index_ != frame_index_) {
            ESP_LOGE(TAG_EYE_GIF, "decode frame %u failed, skip", frame_index_);
            logged_fail_index_ = frame_index_;
        }
        return;
    }
    logged_fail_index_ = 0xFFFF;
    fps_frames_++;
    // DecodeFrame 内部已按变化行带失效，无需再整屏 set_src
}

void EyeGif::FpsTimerCb(lv_timer_t* timer) {
    auto* self = static_cast<EyeGif*>(lv_timer_get_user_data(timer));
    uint32_t fps = self->fps_frames_;
    self->fps_frames_ = 0;
    if (self->overlay_ != nullptr) {
        lv_label_set_text_fmt(self->overlay_, "%lu fps | %s", static_cast<unsigned long>(fps),
                              self->status_.c_str());
    }
}
