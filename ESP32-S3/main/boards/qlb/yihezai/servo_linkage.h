#ifndef SERVO_LINKAGE_H
#define SERVO_LINKAGE_H

// 只读姿态联动：从舵机板状态帧里的舵机角度/电量/状态推导眼神、表情和提示音。
// 纯逻辑，不依赖 ESP-IDF，也不发送任何舵机控制命令；主机上可单独编译和单元测试。
//
// 输入是板级代码从 robot_state_t 摘出来的 Snapshot（单位仍是协议里的 0.1°）：
//   - 脖子转动（servo4）相对基线的角度 -> 眼神看向左/右（带去抖和迟滞）
//   - 左右手臂（servo1/servo2）离开基线 -> 单臂举起 / 挥手 / 双臂举起
//   - 运行状态/错误码 -> 异常提醒；电量过低 -> 低电提醒
// 基线默认取首次有效状态帧（或由 MCP 工具重新校准）；所有判定都用工况相对基线的
// 偏移，不假设舵机绝对零位。
//
// 眼方向和动作方向沿用 eye_expression.h：负 = 机器人自己的左侧，正 = 右侧。
// 协议里脖子转动角度增大对应哪一侧取决于舵机安装方向；这里约定“角度增大 = 向右”，
// 真机若相反把 kNeckYawSign 改为 -1（测试和 README 里也有说明）。

#include <cstdint>

namespace servo_linkage {

inline constexpr int kGazeNone = 0;
inline constexpr int kGazeLeft = -1;   // 机器人自己的左侧（与 eye_expression::kGazeLeft 一致）
inline constexpr int kGazeRight = 1;   // 机器人自己的右侧

// ---- 可调参数（角度单位 0.1°，时间单位 ms） ----
inline constexpr int kNeckEngageD0 = 250;          // 脖子转动超过 25° 才开始看向一侧
inline constexpr int kNeckReleaseD0 = 120;         // 回到 12° 以内才回正（迟滞）
inline constexpr uint32_t kNeckDebounceMs = 150;   // 方向需要持续这么久才生效
inline constexpr int kNeckYawSign = 1;             // +1：角度增大=右；真机相反改成 -1

inline constexpr int kArmRaiseD0 = 250;            // 手臂偏离基线 25° 算抬起
inline constexpr int kArmRestD0 = 120;             // 回到 12° 以内算放下（迟滞）
inline constexpr int kArmStepD0 = 60;              // 挥手判定：单步有效摆动 6°
inline constexpr uint32_t kArmHoldMs = 700;        // 单臂稳定抬起这么久算“举手”
inline constexpr uint32_t kArmStillMs = 350;       // 最近这么久没大幅移动才算稳定
inline constexpr uint32_t kBothArmsHoldMs = 400;   // 双臂稳定举起这么久算“双手举起”
inline constexpr uint32_t kWaveWindowMs = 900;     // 两次反向挥动间隔上限
inline constexpr uint32_t kWaveMinReversalMs = 80; // 过快的反向视为抖动
inline constexpr int kWaveReversals = 2;           // 连续反向 2 次（至少 3 个摆臂）算挥手

inline constexpr uint32_t kFaultDebounceMs = 300;       // 异常持续这么久才提醒
inline constexpr uint32_t kLowBatteryDebounceMs = 500;  // 低电持续这么久才提醒
inline constexpr uint8_t kLowBatteryOnPercent = 15;     // <=15% 触发
inline constexpr uint8_t kLowBatteryOffPercent = 25;    // >=25% 解除锁存

// 表情/提示音保持时长，由显示类/板级代码使用
inline constexpr int kGestureReactionMs = 2500;
inline constexpr int kFaultReactionMs = 4000;
inline constexpr int kLowBatteryReactionMs = 5000;

// 协议里的手臂/脖子字段顺序：0 左手臂、1 右手臂、脖子俯仰、脖子转动
struct Input {
    bool valid = false;
    bool has_arm[2] = {false, false};  // 0 左手臂，1 右手臂
    uint16_t arm_d0[2] = {0, 0};       // 0.1°
    bool has_neck_pitch = false;
    uint16_t neck_pitch_d0 = 0;        // 0.1°
    bool has_neck_yaw = false;
    uint16_t neck_yaw_d0 = 0;          // 0.1°
    bool has_status = false;
    uint8_t status = 0;                // robot_status_t
    uint8_t error_code = 0;            // robot_error_t
    bool has_battery = false;
    uint8_t battery_percent = 0;
};

enum class Sound {
    kNone,
    kPopup,       // 举手 / 挥手
    kSuccess,     // 双手举起
    kExclamation, // 故障
    kLowBattery,  // 低电 / 欠压
};

enum class Event {
    kNone,
    kWave,          // 单手挥手
    kArmRaised,     // 单手稳定举起
    kBothArmsUp,    // 双手举起
    kFault,         // 运行异常/急停/错误码
    kLowBattery,    // 电量过低
};

struct Output {
    int gaze = kGazeNone;          // 当前脖子转动对应的眼神方向（持续状态）
    bool gaze_changed = false;     // 本次调用是否改变了 gaze
    Event event = Event::kNone;    // 本次新触发的动作/提醒事件
    const char* expression = "";   // 事件要显示的表情语义名（配合 SetLinkageReaction）
    Sound sound = Sound::kNone;    // 事件要播放的提示音
    int duration_ms = 0;           // 表情保持时长
};

// 给 MCP 工具/日志用的只读快照
struct Status {
    bool initialized = false;
    bool have_arm[2] = {false, false};
    int arm_delta_d0[2] = {0, 0};  // 相对基线，0.1°
    bool arm_raised[2] = {false, false};
    bool have_neck_pitch = false;
    int neck_pitch_delta_d0 = 0;
    bool have_neck_yaw = false;
    int neck_yaw_delta_d0 = 0;
    int gaze = kGazeNone;
    Event last_event = Event::kNone;
};

inline const char* EventName(Event event) {
    switch (event) {
        case Event::kWave: return "wave";
        case Event::kArmRaised: return "arm_raised";
        case Event::kBothArmsUp: return "both_arms_up";
        case Event::kFault: return "fault";
        case Event::kLowBattery: return "low_battery";
        case Event::kNone:
        default: return "none";
    }
}

inline const char* SoundName(Sound sound) {
    switch (sound) {
        case Sound::kPopup: return "popup";
        case Sound::kSuccess: return "success";
        case Sound::kExclamation: return "exclamation";
        case Sound::kLowBattery: return "low_battery";
        case Sound::kNone:
        default: return "none";
    }
}

class Linkage {
public:
    // 把当前姿态记为基线并清空所有中间状态。没有有效状态帧时返回 false。
    bool Calibrate(const Input& in, uint64_t now_ms);

    // 输入一帧状态（可重复喂同一帧，时间推进用于稳定计时），返回本拍的眼神和事件。
    Output Update(const Input& in, uint64_t now_ms);

    Status GetStatus() const;

private:
    void UpdateNeck(const Input& in, uint64_t now_ms);
    void UpdateArms(const Input& in, uint64_t now_ms, Output* out);
    void UpdateFault(const Input& in, uint64_t now_ms, Output* out);
    void UpdateLowBattery(const Input& in, uint64_t now_ms, Output* out);

    bool initialized_ = false;

    // 基线（0.1°）
    bool have_arm_[2] = {false, false};
    int base_arm_d0_[2] = {0, 0};
    bool have_neck_pitch_ = false;
    int base_neck_pitch_d0_ = 0;
    bool have_neck_yaw_ = false;
    int base_neck_yaw_d0_ = 0;

    // 当前相对角度与手臂状态
    int arm_delta_d0_[2] = {0, 0};
    bool arm_raised_[2] = {false, false};
    int arm_dir_[2] = {0, 0};             // 最近一次有效摆动方向：-1/0/+1
    int arm_ref_delta_d0_[2] = {0, 0};    // 当前摆动段的参考角度
    int arm_reversals_[2] = {0, 0};
    uint64_t arm_last_reversal_ms_[2] = {0, 0};
    uint64_t arm_last_motion_ms_[2] = {0, 0};
    int neck_pitch_delta_d0_ = 0;
    int neck_yaw_delta_d0_ = 0;

    // 抬起组合的稳定计时与“一次抬起只触发一次”的闩锁（降回基线后解除）
    int pattern_ = 0;                     // 0 都放下 / 1 单臂 / 2 双臂
    uint64_t pattern_since_ms_ = 0;
    bool wave_fired_ = false;
    bool one_fired_ = false;
    bool both_fired_ = false;

    // 眼神去抖
    int gaze_ = kGazeNone;
    int pending_gaze_ = kGazeNone;
    uint64_t pending_gaze_since_ms_ = 0;

    // 异常 / 低电提醒的持续计时与锁存（恢复后解除）
    bool fault_pending_ = false;
    bool fault_latched_ = false;
    uint64_t fault_since_ms_ = 0;
    bool low_battery_pending_ = false;
    bool low_battery_latched_ = false;
    uint64_t low_battery_since_ms_ = 0;

    Event last_event_ = Event::kNone;
};

inline bool Linkage::Calibrate(const Input& in, uint64_t now_ms) {
    if (!in.valid) {
        return false;
    }
    initialized_ = true;
    for (int i = 0; i < 2; i++) {
        have_arm_[i] = in.has_arm[i];
        base_arm_d0_[i] = in.has_arm[i] ? static_cast<int>(in.arm_d0[i]) : 0;
        arm_delta_d0_[i] = 0;
        arm_raised_[i] = false;
        arm_dir_[i] = 0;
        arm_ref_delta_d0_[i] = 0;
        arm_reversals_[i] = 0;
        arm_last_reversal_ms_[i] = now_ms;
        arm_last_motion_ms_[i] = now_ms;
    }
    have_neck_pitch_ = in.has_neck_pitch;
    base_neck_pitch_d0_ = in.has_neck_pitch ? static_cast<int>(in.neck_pitch_d0) : 0;
    neck_pitch_delta_d0_ = 0;
    have_neck_yaw_ = in.has_neck_yaw;
    base_neck_yaw_d0_ = in.has_neck_yaw ? static_cast<int>(in.neck_yaw_d0) : 0;
    neck_yaw_delta_d0_ = 0;

    pattern_ = 0;
    pattern_since_ms_ = now_ms;
    wave_fired_ = false;
    one_fired_ = false;
    both_fired_ = false;

    gaze_ = kGazeNone;
    pending_gaze_ = kGazeNone;
    pending_gaze_since_ms_ = 0;

    fault_pending_ = false;
    fault_latched_ = false;
    fault_since_ms_ = 0;
    low_battery_pending_ = false;
    low_battery_latched_ = false;
    low_battery_since_ms_ = 0;
    last_event_ = Event::kNone;
    return true;
}

inline void Linkage::UpdateNeck(const Input& in, uint64_t now_ms) {
    if (!in.has_neck_yaw) {
        return;  // 当前帧没带脖子数据：保持现有眼神，不拿缺失字段去抖
    }
    if (!have_neck_yaw_) {
        // 校准后才接上的舵机：以第一次出现的位置作为它的基线
        have_neck_yaw_ = true;
        base_neck_yaw_d0_ = static_cast<int>(in.neck_yaw_d0);
    }
    const int delta =
        (static_cast<int>(in.neck_yaw_d0) - base_neck_yaw_d0_) * kNeckYawSign;
    neck_yaw_delta_d0_ = delta;

    int target = gaze_;
    if (gaze_ == kGazeNone) {
        if (delta >= kNeckEngageD0) {
            target = kGazeRight;
        } else if (delta <= -kNeckEngageD0) {
            target = kGazeLeft;
        }
    } else if (gaze_ == kGazeRight) {
        if (delta <= -kNeckEngageD0) {
            target = kGazeLeft;
        } else if (delta < kNeckReleaseD0) {
            target = kGazeNone;
        }
    } else {
        if (delta >= kNeckEngageD0) {
            target = kGazeRight;
        } else if (delta > -kNeckReleaseD0) {
            target = kGazeNone;
        }
    }

    if (target == gaze_) {
        pending_gaze_ = gaze_;
        pending_gaze_since_ms_ = 0;
        return;
    }
    if (pending_gaze_ != target) {
        pending_gaze_ = target;
        pending_gaze_since_ms_ = now_ms;
        return;
    }
    if (now_ms - pending_gaze_since_ms_ >= kNeckDebounceMs) {
        gaze_ = target;
        pending_gaze_ = gaze_;
        pending_gaze_since_ms_ = 0;
    }
}

inline void Linkage::UpdateFault(const Input& in, uint64_t now_ms, Output* out) {
    const bool fault = in.has_status &&
                       (in.status == 2 || in.status == 3 || in.error_code != 0);
    if (!fault) {
        fault_pending_ = false;
        fault_latched_ = false;
        return;
    }
    if (fault_latched_) {
        return;
    }
    if (!fault_pending_) {
        fault_pending_ = true;
        fault_since_ms_ = now_ms;
        return;
    }
    if (now_ms - fault_since_ms_ < kFaultDebounceMs) {
        return;
    }
    fault_pending_ = false;
    fault_latched_ = true;
    out->event = Event::kFault;
    if (in.error_code == 5) {  // 欠压：困倦眼 + 低电音
        out->expression = "sleepy";
        out->sound = Sound::kLowBattery;
    } else {
        out->expression = "surprised";
        out->sound = Sound::kExclamation;
    }
    out->duration_ms = kFaultReactionMs;
}

inline void Linkage::UpdateLowBattery(const Input& in, uint64_t now_ms, Output* out) {
    if (!in.has_battery) {
        return;
    }
    if (in.battery_percent >= kLowBatteryOffPercent) {
        low_battery_pending_ = false;
        low_battery_latched_ = false;
        return;
    }
    if (in.battery_percent > kLowBatteryOnPercent) {
        low_battery_pending_ = false;
        return;
    }
    if (low_battery_latched_) {
        return;
    }
    if (!low_battery_pending_) {
        low_battery_pending_ = true;
        low_battery_since_ms_ = now_ms;
        return;
    }
    if (now_ms - low_battery_since_ms_ < kLowBatteryDebounceMs) {
        return;
    }
    low_battery_pending_ = false;
    low_battery_latched_ = true;
    out->event = Event::kLowBattery;
    out->expression = "sleepy";
    out->sound = Sound::kLowBattery;
    out->duration_ms = kLowBatteryReactionMs;
}

inline void Linkage::UpdateArms(const Input& in, uint64_t now_ms, Output* out) {
    for (int i = 0; i < 2; i++) {
        if (!in.has_arm[i]) {
            // 当前帧没带这只手臂：不拿旧角度继续累计，也不清掉基线
            arm_raised_[i] = false;
            arm_dir_[i] = 0;
            arm_reversals_[i] = 0;
            continue;
        }
        if (!have_arm_[i]) {
            have_arm_[i] = true;
            base_arm_d0_[i] = static_cast<int>(in.arm_d0[i]);
            arm_raised_[i] = false;
            arm_dir_[i] = 0;
            arm_reversals_[i] = 0;
            arm_ref_delta_d0_[i] = 0;
            arm_last_reversal_ms_[i] = now_ms;
            arm_last_motion_ms_[i] = now_ms;
        }

        const int delta = static_cast<int>(in.arm_d0[i]) - base_arm_d0_[i];
        arm_delta_d0_[i] = delta;
        const int magnitude = delta < 0 ? -delta : delta;

        if (!arm_raised_[i]) {
            if (magnitude >= kArmRaiseD0) {
                arm_raised_[i] = true;
                arm_ref_delta_d0_[i] = delta;
                arm_dir_[i] = 0;
                arm_reversals_[i] = 0;
                arm_last_reversal_ms_[i] = now_ms;
                arm_last_motion_ms_[i] = now_ms;
            }
        } else if (magnitude <= kArmRestD0) {
            arm_raised_[i] = false;
            arm_dir_[i] = 0;
            arm_reversals_[i] = 0;
            arm_ref_delta_d0_[i] = delta;
        }
        if (!arm_raised_[i]) {
            continue;
        }

        const int moved = delta - arm_ref_delta_d0_[i];
        const int moved_magnitude = moved < 0 ? -moved : moved;
        if (moved_magnitude < kArmStepD0) {
            continue;
        }
        const int direction = moved > 0 ? 1 : -1;
        if (arm_dir_[i] == 0) {
            arm_dir_[i] = direction;
            arm_reversals_[i] = 0;
            arm_last_reversal_ms_[i] = now_ms;
        } else if (direction != arm_dir_[i]) {
            const uint64_t gap = now_ms - arm_last_reversal_ms_[i];
            if (gap >= kWaveMinReversalMs && gap <= kWaveWindowMs) {
                arm_reversals_[i] += 1;
            } else {
                arm_reversals_[i] = 1;
            }
            arm_last_reversal_ms_[i] = now_ms;
            arm_dir_[i] = direction;
        }
        arm_ref_delta_d0_[i] = delta;
        arm_last_motion_ms_[i] = now_ms;
    }

    const int raised_count = (arm_raised_[0] ? 1 : 0) + (arm_raised_[1] ? 1 : 0);
    if (raised_count != pattern_) {
        pattern_ = raised_count;
        pattern_since_ms_ = now_ms;
        if (pattern_ == 0) {
            wave_fired_ = false;
            one_fired_ = false;
            both_fired_ = false;
        }
    }
    if (pattern_ == 0 || out->event != Event::kNone) {
        return;
    }

    if (pattern_ == 1) {
        const int idx = arm_raised_[0] ? 0 : 1;
        if (!wave_fired_ && arm_reversals_[idx] >= kWaveReversals) {
            wave_fired_ = true;
            out->event = Event::kWave;
            out->expression = "winking";
            out->sound = Sound::kPopup;
            out->duration_ms = kGestureReactionMs;
            return;
        }
        if (!wave_fired_ && !one_fired_ && now_ms - pattern_since_ms_ >= kArmHoldMs &&
            now_ms - arm_last_motion_ms_[idx] >= kArmStillMs) {
            one_fired_ = true;
            out->event = Event::kArmRaised;
            out->expression = "happy";
            out->sound = Sound::kPopup;
            out->duration_ms = kGestureReactionMs;
        }
        return;
    }

    if (!both_fired_ && now_ms - pattern_since_ms_ >= kBothArmsHoldMs) {
        both_fired_ = true;
        one_fired_ = true;  // 双臂放下其中一只时，剩下的手臂不再当作新的“单手举起”
        out->event = Event::kBothArmsUp;
        out->expression = "loving";
        out->sound = Sound::kSuccess;
        out->duration_ms = kGestureReactionMs;
    }
}

inline Output Linkage::Update(const Input& in, uint64_t now_ms) {
    Output out;
    if (!in.valid) {
        return out;
    }
    if (!initialized_) {
        Calibrate(in, now_ms);
        out.gaze = gaze_;
        return out;
    }

    const int previous_gaze = gaze_;
    UpdateNeck(in, now_ms);

    if (in.has_neck_pitch) {
        if (!have_neck_pitch_) {
            have_neck_pitch_ = true;
            base_neck_pitch_d0_ = static_cast<int>(in.neck_pitch_d0);
        }
        neck_pitch_delta_d0_ = static_cast<int>(in.neck_pitch_d0) - base_neck_pitch_d0_;
    }

    UpdateFault(in, now_ms, &out);
    if (out.event == Event::kNone) {
        UpdateLowBattery(in, now_ms, &out);
    }
    UpdateArms(in, now_ms, &out);

    out.gaze = gaze_;
    out.gaze_changed = (gaze_ != previous_gaze);
    if (out.event != Event::kNone) {
        last_event_ = out.event;
    }
    return out;
}

inline Status Linkage::GetStatus() const {
    Status status;
    status.initialized = initialized_;
    for (int i = 0; i < 2; i++) {
        status.have_arm[i] = have_arm_[i];
        status.arm_delta_d0[i] = arm_delta_d0_[i];
        status.arm_raised[i] = arm_raised_[i];
    }
    status.have_neck_pitch = have_neck_pitch_;
    status.neck_pitch_delta_d0 = neck_pitch_delta_d0_;
    status.have_neck_yaw = have_neck_yaw_;
    status.neck_yaw_delta_d0 = neck_yaw_delta_d0_;
    status.gaze = gaze_;
    status.last_event = last_event_;
    return status;
}

}  // namespace servo_linkage

#endif  // SERVO_LINKAGE_H
