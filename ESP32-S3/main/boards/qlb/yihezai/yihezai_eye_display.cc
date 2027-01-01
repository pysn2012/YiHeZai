#include "yihezai_eye_display.h"

#include "assets.h"
#include "assets/lang_config.h"
#include "config.h"
#include "secondary_display.h"
#include "sync_flush.h"

#include <esp_lcd_panel_ops.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cstring>
#include <limits>

static const char* TAG_EYE = "YiHezaiEye";

// 小智状态字 -> 对话状态：只认"连接中"和"聆听中"两个词，其余一律算 kOther
static eye_expression::Status ParseStatus(const char* status) {
    if (status == nullptr) {
        return eye_expression::Status::kOther;
    }
    if (strcmp(status, Lang::Strings::CONNECTING) == 0) {
        return eye_expression::Status::kConnecting;
    }
    if (strcmp(status, Lang::Strings::LISTENING) == 0) {
        return eye_expression::Status::kListening;
    }
    return eye_expression::Status::kOther;
}

// CMake EMBED_FILES 嵌入的右眼动画（tools/gif_to_rgb565.py 预解码的 RGB565 RLE）
extern const char right_eye_rle_start[] asm("_binary_right_eye_rle_start");
extern const char right_eye_rle_end[] asm("_binary_right_eye_rle_end");

void YiHezaiEyeDisplay::SetupUI() {
    {
        DisplayLockGuard lock(this);
        // 装在父类 SetupUI 之前：父类创建的任何控件失效都会触发刷屏，让主屏尽早
        // 进入同步模式（与副屏共用 SPI2，交错即 crash，见 sync_flush.h；主屏构造到
        // 这里的启动窗口内仍异步，若启动期仍 crash 请把 Install 挪进 SpiLcdDisplay
        // 构造函数 add_disp 之后）。panel_io_/panel_ 是 LcdDisplay 的 protected 成员，
        // 若 fork 字段名不同请对应改。
        SpiSyncFlush::Install(display_, panel_, panel_io_, "main");
    }

    // 构建完整小智 chrome（status_bar_/chat_message_label_/emoji 等），保证框架
    // 后续调用（SetChatMessage/UpdateStatusBar/…）不崩——随后立即进眼模式：
    // 双眼从上电起就是眼睛，无白底文字期。系统信息走眼模式通知条（EnterEyeMode
    // 里创建），激活码/配网等对用户可见。
    SpiLcdDisplay::SetupUI();
    EnterEyeMode();
}

void YiHezaiEyeDisplay::EnterEyeMode() {
    if (eye_mode_) {
        return;
    }
    eye_mode_ = true;  // 一次性闩锁，先置位防重入（副屏切换失败也不重试）
    ESP_LOGI(TAG_EYE, "entering eye mode at boot (both eyes to GIF)");

    {
        DisplayLockGuard lock(this);

        // 隐藏全部 chrome：眼睛屏不显示状态栏/字幕/表情/预览
        auto hide = [](lv_obj_t* o) {
            if (o) {
                lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
            }
        };
        hide(top_bar_);
        hide(status_bar_);
        hide(content_);
        hide(container_);
        hide(side_bar_);
        hide(bottom_bar_);
        hide(chat_message_label_);
        hide(emoji_box_);
        hide(emoji_label_);
        hide(emoji_image_);
        hide(preview_image_);
        hide(notification_label_);  // 挂在 status_bar_ 上，随容器一起隐藏
        hide(low_battery_popup_);

        // 主屏铺右眼 GIF。display_ 是 LvglDisplay 的 protected 成员。
        lv_obj_t* scr = lv_display_get_screen_active(display_);
        lv_obj_set_style_bg_color(scr, lv_color_hex(0x101010), 0);
        eye_gif_.Build(scr, right_eye_rle_start, right_eye_rle_end - right_eye_rle_start);
        eye_gif_.Start();

        // 眼模式系统通知条：独立挂 screen 顶层（框架 notification_label_ 随
        // status_bar_ 隐藏不可用），承载激活码/配网提示/OTA 进度等必须人看的信息
        eye_notification_ = lv_label_create(scr);
        LV_FONT_DECLARE(font_noto_sans_basic_20_4);
        lv_obj_set_style_text_font(eye_notification_, &font_noto_sans_basic_20_4, 0);
        lv_obj_set_style_text_color(eye_notification_, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_color(eye_notification_, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(eye_notification_, LV_OPA_70, 0);
        lv_obj_set_style_radius(eye_notification_, 8, 0);
        lv_obj_set_style_pad_all(eye_notification_, 6, 0);
        lv_obj_set_width(eye_notification_, 200);  // 圆屏（r=120）上部弦宽内
        lv_label_set_long_mode(eye_notification_, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_text_align(eye_notification_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(eye_notification_, LV_ALIGN_TOP_MID, 0, 20);
        lv_obj_add_flag(eye_notification_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(eye_notification_, -1);  // 置顶（GIF 之上）

        esp_timer_create_args_t notif_timer_args = {
            .callback =
                [](void* arg) {
                    auto* self = static_cast<YiHezaiEyeDisplay*>(arg);
                    DisplayLockGuard lock(self);
                    if (self->eye_notification_ != nullptr) {
                        lv_obj_add_flag(self->eye_notification_, LV_OBJ_FLAG_HIDDEN);
                    }
                },
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "eye_notif",
            .skip_unhandled_events = false,
        };
        ESP_ERROR_CHECK(esp_timer_create(&notif_timer_args, &eye_notif_timer_));

        // 临时表情 / 眼神跟随到时清除：回到此刻该显示的表情。回调在 esp_timer 任务里，
        // 同样自行持锁。
        esp_timer_create_args_t expiry_timer_args = {
            .callback =
                [](void* arg) {
                    auto* self = static_cast<YiHezaiEyeDisplay*>(arg);
                    DisplayLockGuard lock(self);
                    self->ExpireDueExpressions();
                },
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "eye_expiry",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&expiry_timer_args, &expiry_timer_));
    }

    // 副屏同步切左眼（副屏 EnterEyeMode 自行持锁，与本屏共用全局递归锁）
    if (secondary_ != nullptr) {
        secondary_->EnterEyeMode();
    }
}

void YiHezaiEyeDisplay::ShowEyeNotification(const char* text, int duration_ms) {
    DisplayLockGuard lock(this);
    if (eye_notification_ == nullptr) {
        return;
    }
    lv_label_set_text(eye_notification_, text ? text : "");
    lv_obj_remove_flag(eye_notification_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(eye_notification_, -1);  // 情绪 GIF 重建后仍保持顶层
    if (duration_ms > 0 && eye_notif_timer_ != nullptr) {
        esp_timer_stop(eye_notif_timer_);
        esp_timer_start_once(eye_notif_timer_, static_cast<int64_t>(duration_ms) * 1000);
    }
}

void YiHezaiEyeDisplay::HideEyeNotification() {
    DisplayLockGuard lock(this);
    if (eye_notification_ == nullptr) {
        return;
    }
    if (eye_notif_timer_ != nullptr) {
        esp_timer_stop(eye_notif_timer_);
    }
    lv_obj_add_flag(eye_notification_, LV_OBJ_FLAG_HIDDEN);
}

void YiHezaiEyeDisplay::SetStatus(const char* status) {
    if (eye_mode_) {
        // 回待命（DismissAlert/配网完成）时清掉持久系统通知（激活码/配网提示）
        if (status != nullptr && strcmp(status, Lang::Strings::STANDBY) == 0) {
            HideEyeNotification();
        }
        // 眼模式：状态字（聆听中/说话中/时钟等）不上屏，只拿"连接中/聆听中"联动表情
        DisplayLockGuard lock(this);
        expression_state_.status = ParseStatus(status);
        // 待机小动作只在"待命"状态：收到任何非"待命"状态字都清掉，避免进入对话还继续
        const bool standby = status != nullptr && strcmp(status, Lang::Strings::STANDBY) == 0;
        standby_ = standby;
        if (!standby) {
            ClearIdleLocked();
        }
        // 被叫醒时姿态联动留下的手势表情不再延续（否则唤醒应答 0.5 秒结束后会冒出来）。
        // 只清联动通道，不动用户点的临时表情，保证 v0.4 的唤醒优先级不变。
        if (expression_state_.status == eye_expression::Status::kConnecting) {
            if (!expression_state_.linkage_expression.empty()) {
                expression_state_.linkage_expression.clear();
                linkage_deadline_us_ = 0;
            }
            // 被叫醒也中止序列演出（不恢复演出前角色，下面按规则复位）
            ClearSequenceLocked(false);
        }
        // 每次被叫醒（进入"连接中"）先把角色复位为正常角色，清掉正在显示的临时表情/瞳术。
        // 必须在唤醒应答之前，保证应答用正常角色的 surprised；本来就是正常角色时不动
        // 临时表情（保持 v0.4"点了表情正在显示时不抢画面"的行为）。
        if (expression_state_.status == eye_expression::Status::kConnecting &&
            expression_state_.character != eye_expression::Character::kNormal) {
            ESP_LOGI(TAG_EYE, "wake: reset character to normal");
            expression_state_.character = eye_expression::Character::kNormal;
            expression_state_.override_expression.clear();
            override_deadline_us_ = 0;
        }
        if (eye_expression::WantsWakeAck(expression_state_)) {
            // 唤醒应答：借临时表情通道愣一下（surprised 素材缺失时下面的 RefreshEyes 照常处理）
            ESP_LOGI(TAG_EYE, "wake ack");
            SetOverrideLocked(eye_expression::kWakeAck, eye_expression::kWakeAckMs);
        }
        ScheduleExpiry();  // 清理通道后重排到期定时器（没有到期项时只停不排）
        RefreshEyes();
        return;
    }
    if (secondary_ != nullptr) {
        secondary_->MirrorStatus(status ? status : "");  // 副屏镜像状态文本
    }
    LvglDisplay::SetStatus(status);
    if (status != nullptr && strcmp(status, Lang::Strings::STANDBY) == 0) {
        EnterEyeMode();
    }
}

void YiHezaiEyeDisplay::SetChatMessage(const char* role, const char* content) {
    if (eye_mode_) {
        // 眼模式下聊天/系统消息一律不上屏（保持双眼纯净）：启动期 UserAgent、
        // 网络连接状态、服务器消息、对话字幕等全部静默（串口日志可查）。
        // 必须人看的激活码/配网提示由 Application::Alert 走 ShowNotification
        // 持久通知条通道，不经此函数。
        return;
    }
    if (secondary_ != nullptr) {
        secondary_->MirrorChatMessage(content ? content : "");  // 副屏镜像提示语
    }
    LcdDisplay::SetChatMessage(role, content);
}

void YiHezaiEyeDisplay::SetEmotion(const char* emotion) {
    if (eye_mode_) {
        // 眼睛模式：记下情绪词，由 RefreshEyes 决定双眼动画（正常角色保留 10 种情绪素材，
        // 服务端 21 个标准情绪词里的旧别名映射到保留的表情；临时表情生效期间下发情绪
        // 不会改变画面）。
        ESP_LOGI(TAG_EYE, "emotion=%s", emotion ? emotion : "(null)");
        DisplayLockGuard lock(this);  // expression_state_/眼睛切换均需持锁
        expression_state_.emotion = emotion ? emotion : "";
        RefreshEyes();
        return;
    }
    // 阶段一走原生表现：开机 robot_2 logo、配网 gear、资源下载 cloud_download 等
    LcdDisplay::SetEmotion(emotion);
}

void YiHezaiEyeDisplay::RefreshEyes() {
    const std::string target = eye_expression::Select(expression_state_);
    eye_gif_.SetStatusText(target);  // 调试覆盖层里显示的也是实际播放的表情
    ApplyEmotionEyes(target);
}

bool YiHezaiEyeDisplay::SetExpressionOverride(const std::string& expression, int duration_ms) {
    if (!eye_mode_) {
        return false;  // 还没进入眼模式（工具此时也不可能被调用到）
    }
    DisplayLockGuard lock(this);
    if (!SetOverrideLocked(expression, duration_ms)) {
        return false;
    }
    // 点名新表情会中断正在播放的序列演出/待机小动作（保留当前角色，不恢复到演出前角色）
    bool cleared = false;
    if (sequence_scene_ != eye_sequence::Scene::kNone) {
        ClearSequenceLocked(false);
        cleared = true;
    }
    if (!expression_state_.idle_expression.empty()) {
        ClearIdleLocked();
        cleared = true;
    }
    if (cleared) {
        ScheduleExpiry();
    }
    RefreshEyes();
    ESP_LOGI(TAG_EYE, "expression override '%s' for %d ms", expression.c_str(), duration_ms);
    return true;
}

bool YiHezaiEyeDisplay::SetCharacter(const std::string& character) {
    if (!eye_mode_) {
        return false;  // 还没进入眼模式（工具此时也不可能被调用到）
    }
    eye_expression::Character parsed = eye_expression::Character::kNormal;
    if (!eye_expression::ParseCharacter(character, &parsed)) {
        return false;  // 只认 normal / sharingan；无效名字不改画面
    }
    DisplayLockGuard lock(this);
    if (expression_state_.character == parsed) {
        return true;  // 已经是这个角色：不重建画面，也不打断正在显示的临时表情
    }
    if (!expression_state_.override_expression.empty()) {
        ESP_LOGI(TAG_EYE, "character switch clears expression override '%s'",
                 expression_state_.override_expression.c_str());
    }
    expression_state_.character = parsed;
    expression_state_.override_expression.clear();
    override_deadline_us_ = 0;
    // 切换角色也取消正在播放的序列演出和待机小动作（不恢复到演出前角色，按新角色刷新）
    ClearSequenceLocked(false);
    ClearIdleLocked();
    ScheduleExpiry();  // 临时表情清掉了，眼神跟随若还在生效继续按它的截止时刻排
    RefreshEyes();
    ESP_LOGI(TAG_EYE, "character switched to '%s'", eye_expression::CharacterName(parsed));
    return true;
}

bool YiHezaiEyeDisplay::SetOverrideLocked(const std::string& expression, int duration_ms) {
    // 先按当前角色判断这个名字能不能点，再查对应素材是否存在；拼错或当前角色不支持的
    // 请求不改画面，由调用方提示可用表情。
    const std::string asset =
        eye_expression::ResolveOverride(expression_state_.character, expression);
    if (asset.empty()) {
        return false;
    }
    void* data = nullptr;
    size_t size = 0;
    if (!Assets::GetInstance().GetAssetData(asset + "_right.rle", data, size)) {
        return false;
    }
    expression_state_.override_expression = expression;
    override_deadline_us_ =
        duration_ms > 0 ? esp_timer_get_time() + static_cast<int64_t>(duration_ms) * 1000
                        : (std::numeric_limits<int64_t>::max)();
    ScheduleExpiry();
    return true;
}

void YiHezaiEyeDisplay::SetMotionGaze(int direction) {
    if (!eye_mode_) {
        return;
    }
    DisplayLockGuard lock(this);
    expression_state_.gaze = direction < 0 ? eye_expression::kGazeLeft
                           : direction > 0 ? eye_expression::kGazeRight
                                           : eye_expression::kGazeNone;
    gaze_deadline_us_ = expression_state_.gaze == eye_expression::kGazeNone
                            ? 0
                            : esp_timer_get_time() +
                                  static_cast<int64_t>(eye_expression::kGazeHoldMs) * 1000;
    ScheduleExpiry();
    RefreshEyes();
    ESP_LOGI(TAG_EYE, "motion gaze %d", expression_state_.gaze);
}

void YiHezaiEyeDisplay::SetPostureGaze(int direction) {
    if (!eye_mode_) {
        return;
    }
    DisplayLockGuard lock(this);
    const int next = direction < 0 ? eye_expression::kGazeLeft
                    : direction > 0 ? eye_expression::kGazeRight
                                    : eye_expression::kGazeNone;
    if (expression_state_.posture_gaze == next) {
        return;
    }
    expression_state_.posture_gaze = next;
    RefreshEyes();  // 没有独立到期时刻：手动眼神/临时表情结束时自然会回到脖子方向
    ESP_LOGI(TAG_EYE, "posture gaze %d", next);
}

bool YiHezaiEyeDisplay::SetLinkageReaction(const std::string& expression, int duration_ms) {
    if (!eye_mode_) {
        return false;
    }
    DisplayLockGuard lock(this);
    // 联动表情只接受服务端标准情绪词（含 11 个旧别名），再按当前角色映射素材；
    // 瞳术名、内部素材名和状态表情名都不能从联动通道进来。
    if (!eye_expression::IsStandardEmotion(expression)) {
        return false;
    }
    const std::string asset =
        eye_expression::ResolveOverride(expression_state_.character, expression);
    if (asset.empty()) {
        return false;
    }
    void* data = nullptr;
    size_t size = 0;
    if (!Assets::GetInstance().GetAssetData(asset + "_right.rle", data, size)) {
        return false;
    }
    expression_state_.linkage_expression = expression;
    linkage_deadline_us_ =
        duration_ms > 0 ? esp_timer_get_time() + static_cast<int64_t>(duration_ms) * 1000
                        : (std::numeric_limits<int64_t>::max)();
    ScheduleExpiry();
    RefreshEyes();
    ESP_LOGI(TAG_EYE, "linkage reaction '%s' for %d ms", expression.c_str(), duration_ms);
    return true;
}

void YiHezaiEyeDisplay::ClearLinkageReaction() {
    if (!eye_mode_) {
        return;
    }
    DisplayLockGuard lock(this);
    if (expression_state_.linkage_expression.empty()) {
        return;
    }
    expression_state_.linkage_expression.clear();
    linkage_deadline_us_ = 0;
    ScheduleExpiry();
    RefreshEyes();
    ESP_LOGI(TAG_EYE, "linkage reaction cleared");
}

void YiHezaiEyeDisplay::ClearSequenceLocked(bool restore_character) {
    if (sequence_scene_ == eye_sequence::Scene::kNone &&
        expression_state_.sequence_expression.empty()) {
        return;
    }
    if (restore_character) {
        expression_state_.character = sequence_previous_character_;
    }
    sequence_scene_ = eye_sequence::Scene::kNone;
    sequence_step_ = 0;
    sequence_step_deadline_us_ = 0;
    expression_state_.sequence_expression.clear();
}

void YiHezaiEyeDisplay::ClearIdleLocked() {
    if (expression_state_.idle_expression.empty() && idle_deadline_us_ == 0) {
        return;
    }
    expression_state_.idle_expression.clear();
    idle_deadline_us_ = 0;
}

bool YiHezaiEyeDisplay::PlaySequence(const std::string& scene_name) {
    if (!eye_mode_) {
        return false;
    }
    eye_sequence::Scene scene = eye_sequence::Scene::kNone;
    if (!eye_sequence::ParseScene(scene_name, &scene)) {
        return false;
    }
    const eye_sequence::Plan plan = eye_sequence::GetPlan(scene);
    if (plan.steps == nullptr || plan.step_count <= 0 ||
        plan.step_count > eye_sequence::kMaxSteps) {
        return false;
    }
    DisplayLockGuard lock(this);
    const eye_expression::Character target =
        plan.forces_sharingan ? eye_expression::Character::kSharingan
                              : expression_state_.character;
    // 开始前检查每一步：语义名必须在目标角色下可解析、对应素材存在、时长合法。
    // 任一步不满足就整个场景拒绝，不改变当前画面/角色。
    for (int i = 0; i < plan.step_count; i++) {
        const char* raw = plan.steps[i].expression;
        if (raw == nullptr || plan.steps[i].duration_ms < eye_sequence::kMinStepMs) {
            return false;
        }
        const std::string asset =
            eye_expression::ResolveOverride(target, std::string(raw));
        if (asset.empty()) {
            return false;
        }
        void* data = nullptr;
        size_t size = 0;
        if (!Assets::GetInstance().GetAssetData(asset + "_right.rle", data, size)) {
            return false;
        }
    }
    // 正在播另一个序列时保留最初演出前的角色，新序列播完恢复它
    const eye_expression::Character restore =
        sequence_scene_ != eye_sequence::Scene::kNone ? sequence_previous_character_
                                                      : expression_state_.character;
    ClearSequenceLocked(false);
    ClearIdleLocked();
    expression_state_.override_expression.clear();
    override_deadline_us_ = 0;
    sequence_previous_character_ = restore;
    expression_state_.character = target;
    sequence_scene_ = scene;
    sequence_step_ = 0;
    expression_state_.sequence_expression = plan.steps[0].expression;
    sequence_step_deadline_us_ =
        esp_timer_get_time() + static_cast<int64_t>(plan.steps[0].duration_ms) * 1000;
    ScheduleExpiry();
    RefreshEyes();
    ESP_LOGI(TAG_EYE, "sequence '%s' started (steps=%d, forces_sharingan=%d)",
             eye_sequence::SceneName(scene), plan.step_count, plan.forces_sharingan ? 1 : 0);
    return true;
}

bool YiHezaiEyeDisplay::CanShowIdleExpression() {
    if (!eye_mode_) {
        return false;
    }
    DisplayLockGuard lock(this);
    return standby_ &&
           expression_state_.override_expression.empty() &&
           sequence_scene_ == eye_sequence::Scene::kNone &&
           expression_state_.linkage_expression.empty() &&
           expression_state_.gaze == eye_expression::kGazeNone &&
           expression_state_.posture_gaze == eye_expression::kGazeNone &&
           expression_state_.status == eye_expression::Status::kOther &&
           expression_state_.idle_expression.empty();
}

bool YiHezaiEyeDisplay::SetIdleExpression(const std::string& expression, int duration_ms) {
    if (!eye_mode_ || duration_ms <= 0) {
        return false;
    }
    DisplayLockGuard lock(this);
    // 只在设备待命、没有任何高优先级输入时接受；只认 21 个标准情绪词并按当前角色映射
    if (!standby_ || !expression_state_.override_expression.empty() ||
        sequence_scene_ != eye_sequence::Scene::kNone ||
        !expression_state_.linkage_expression.empty() ||
        expression_state_.gaze != eye_expression::kGazeNone ||
        expression_state_.posture_gaze != eye_expression::kGazeNone ||
        expression_state_.status != eye_expression::Status::kOther ||
        !expression_state_.idle_expression.empty()) {
        return false;
    }
    if (!eye_expression::IsStandardEmotion(expression)) {
        return false;
    }
    const std::string asset =
        eye_expression::ResolveOverride(expression_state_.character, expression);
    if (asset.empty()) {
        return false;
    }
    void* data = nullptr;
    size_t size = 0;
    if (!Assets::GetInstance().GetAssetData(asset + "_right.rle", data, size)) {
        return false;
    }
    expression_state_.idle_expression = expression;
    idle_deadline_us_ =
        esp_timer_get_time() + static_cast<int64_t>(duration_ms) * 1000;
    ScheduleExpiry();
    RefreshEyes();
    ESP_LOGI(TAG_EYE, "idle expression '%s' for %d ms", expression.c_str(), duration_ms);
    return true;
}

void YiHezaiEyeDisplay::ScheduleExpiry() {
    if (expiry_timer_ == nullptr) {
        return;
    }
    // 取最早的截止时刻排一次性定时器；没有生效中的（或永不到期）就只停不排
    int64_t next = (std::numeric_limits<int64_t>::max)();
    if (!expression_state_.override_expression.empty()) {
        next = std::min(next, override_deadline_us_);
    }
    if (expression_state_.gaze != eye_expression::kGazeNone) {
        next = std::min(next, gaze_deadline_us_);
    }
    if (!expression_state_.linkage_expression.empty()) {
        next = std::min(next, linkage_deadline_us_);
    }
    if (sequence_scene_ != eye_sequence::Scene::kNone) {
        next = std::min(next, sequence_step_deadline_us_);
    }
    if (!expression_state_.idle_expression.empty()) {
        next = std::min(next, idle_deadline_us_);
    }
    esp_timer_stop(expiry_timer_);  // 重新计时；尚未启动时返回错误码，忽略
    if (next != (std::numeric_limits<int64_t>::max)()) {
        const int64_t remaining_us = std::max<int64_t>(0, next - esp_timer_get_time());
        esp_timer_start_once(expiry_timer_, static_cast<uint64_t>(remaining_us));
    }
}

void YiHezaiEyeDisplay::ExpireDueExpressions() {
    // 定时器到点后、拿到锁之前，可能已被新的表情或眼神重新计时：以截止时刻为准，只清到期的
    const int64_t now = esp_timer_get_time();
    bool changed = false;
    if (!expression_state_.override_expression.empty() && now >= override_deadline_us_) {
        ESP_LOGI(TAG_EYE, "expression override '%s' ended",
                 expression_state_.override_expression.c_str());
        expression_state_.override_expression.clear();
        changed = true;
    }
    if (expression_state_.gaze != eye_expression::kGazeNone && now >= gaze_deadline_us_) {
        ESP_LOGI(TAG_EYE, "motion gaze ended");
        expression_state_.gaze = eye_expression::kGazeNone;
        changed = true;
    }
    if (!expression_state_.linkage_expression.empty() && now >= linkage_deadline_us_) {
        ESP_LOGI(TAG_EYE, "linkage reaction '%s' ended",
                 expression_state_.linkage_expression.c_str());
        expression_state_.linkage_expression.clear();
        changed = true;
    }
    if (sequence_scene_ != eye_sequence::Scene::kNone && now >= sequence_step_deadline_us_) {
        const eye_sequence::Plan plan = eye_sequence::GetPlan(sequence_scene_);
        bool advanced = false;
        // 定时器可能迟到：按截止时刻连续推进，跨过的步骤不补播
        while (sequence_scene_ != eye_sequence::Scene::kNone &&
               sequence_step_ + 1 < plan.step_count && now >= sequence_step_deadline_us_) {
            sequence_step_ += 1;
            expression_state_.sequence_expression = plan.steps[sequence_step_].expression;
            sequence_step_deadline_us_ +=
                static_cast<int64_t>(plan.steps[sequence_step_].duration_ms) * 1000;
            advanced = true;
        }
        if (sequence_scene_ != eye_sequence::Scene::kNone && now >= sequence_step_deadline_us_) {
            // 最后一步已到：演出结束，恢复播放前的角色
            ESP_LOGI(TAG_EYE, "sequence '%s' finished", eye_sequence::SceneName(sequence_scene_));
            ClearSequenceLocked(true);
            changed = true;
        } else if (advanced) {
            ESP_LOGI(TAG_EYE, "sequence step %d", sequence_step_);
            changed = true;
        }
    }
    if (!expression_state_.idle_expression.empty() && now >= idle_deadline_us_) {
        ESP_LOGI(TAG_EYE, "idle expression '%s' ended",
                 expression_state_.idle_expression.c_str());
        ClearIdleLocked();
        changed = true;
    }
    if (changed) {
        RefreshEyes();
    }
    ScheduleExpiry();  // 没到期的（或这次清除后另一个还在生效的）接着等
}

void YiHezaiEyeDisplay::ApplyEmotionEyes(const std::string& emotion) {
    // 文件名即情绪名：assets 分区 emotions 打包的 .rle（见 main/CMakeLists.txt 的
    // DEFAULT_ASSETS_EXTRA_FILES），由 tools/gen_eyes.py 生成。
    // 主屏用 <情绪>_right.rle（观众视角右边那只眼，内侧在画面左侧）；副屏优先用
    // <情绪>_left.rle——眼皮倾斜、怒气记号、腮红、泪、汗这类有内外侧含义的图案左右眼
    // 不同——没有 _left 时两屏共用。
    // 回退链：
    //   正常角色：未收录的情绪（robot_2/gear/cloud_off 等）回退 neutral，neutral 也没有则保持现状；
    //   写轮眼角色：缺失的写轮眼素材回退三勾玉 sharingan_3tomoe，再缺则回退 neutral，都缺则保持现状。
    const bool sharingan = expression_state_.character == eye_expression::Character::kSharingan;
    const char* role_default =
        sharingan ? eye_expression::kSharinganDefault : eye_expression::kDefault;
    std::string base = emotion;

    auto& assets = Assets::GetInstance();
    void* data = nullptr;
    size_t data_size = 0;
    if (!assets.GetAssetData(base + "_right.rle", data, data_size)) {
        if (base == role_default && !sharingan) {
            return;  // 正常角色的 neutral 也没有：保持现状（内置默认眼或当前情绪）
        }
        base = role_default;
        if (!assets.GetAssetData(base + "_right.rle", data, data_size)) {
            if (!sharingan) {
                return;
            }
            base = eye_expression::kDefault;
            if (!assets.GetAssetData(base + "_right.rle", data, data_size)) {
                return;
            }
        }
    }
    if (base == current_emotion_) {
        return;  // 同情绪不重建：状态机每次回 Idle 都重发 neutral，避免画布反复重分配
    }
    void* left_data = nullptr;
    size_t left_size = 0;
    const bool has_left = assets.GetAssetData(base + "_left.rle", left_data, left_size);

    // 主屏先换，副屏随后（ApplyEyeGif 自行持锁）；两眼先后 Build 期间注册表
    // 始终有一眼在线。换素材前重锚公共时间线，新动画从第 0 帧播起（否则相位是
    // (now - t0) % 新循环长度，起点不可控）；下一拍两眼都按新原点定位，仍然同步。
    lv_obj_t* scr = lv_display_get_screen_active(display_);
    EyeGif::RebaseTimeline();
    eye_gif_.Build(scr, data, data_size);
    eye_gif_.Start();
    if (secondary_ != nullptr) {
        secondary_->ApplyEyeGif(has_left ? left_data : data, has_left ? left_size : data_size);
    }
    current_emotion_ = base;
    // 新 GIF 对象在通知条之上，重置顶保证系统通知可见性
    if (eye_notification_ != nullptr &&
        !lv_obj_has_flag(eye_notification_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_move_to_index(eye_notification_, -1);
    }
    ESP_LOGI(TAG_EYE, "eyes switched to '%s'%s (from '%s')", base.c_str(), has_left ? "+left" : "",
             emotion.c_str());
}

void YiHezaiEyeDisplay::ShowNotification(const char* notification, int duration_ms) {
    if (eye_mode_) {
        // OTA 进度/版本提示等：按调用方时长叠加显示，不遮挡常驻眼睛主体
        ShowEyeNotification(notification, duration_ms);
        return;
    }
    LvglDisplay::ShowNotification(notification, duration_ms);
}

void YiHezaiEyeDisplay::ShowNotification(const std::string& notification, int duration_ms) {
    if (eye_mode_) {
        ShowEyeNotification(notification.c_str(), duration_ms);
        return;
    }
    LvglDisplay::ShowNotification(notification, duration_ms);
}

void YiHezaiEyeDisplay::ClearChatMessages() {
    if (eye_mode_) {
        return;  // chrome 已隐藏，无需清理
    }
    LcdDisplay::ClearChatMessages();
}

void YiHezaiEyeDisplay::RevivePanel() {
    if (panel_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(this);  // 与 LVGL 刷新任务串行，独占总线后再动面板
    ESP_LOGW(TAG_EYE, "reviving primary panel (re-init registers, no hw reset)");
    // 绝不能调 esp_lcd_panel_reset()：RST(GPIO18) 与副屏共享，会把另一只眼一起带走。
    // esp_lcd_panel_init() 只重发寄存器初始化表（含 SLPOUT），足以把被杂散
    // DISPOFF/SLPIN 或内部复位（GC9A01 复位默认 sleep + display off）的面板拉回来。
    esp_lcd_panel_init(panel_);
    // init 表会覆盖 MADCTL/INV 等寄存器，按启动序列（YiHezai.cc InitializeDisplay）重发属性
    esp_lcd_panel_invert_color(panel_, DISPLAY_INVERT_COLOR);
    esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY);
    esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
    esp_lcd_panel_disp_on_off(panel_, true);
    if (display_ != nullptr) {
        lv_obj_invalidate(lv_display_get_screen_active(display_));  // 触发整屏重绘
    }
}
