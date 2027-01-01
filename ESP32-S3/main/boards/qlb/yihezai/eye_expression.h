#ifndef EYE_EXPRESSION_H
#define EYE_EXPRESSION_H

// 眼睛表情选择：根据角色和各路输入决定两眼此刻该显示哪个表情。
//
// 纯逻辑，不依赖 ESP-IDF，可以在主机上编译和单元测试；yihezai_eye_display.cc 只负责
// 把选出的表情名喂给 ApplyEmotionEyes（查不到素材时那里会按角色回退）。
//
// 两个角色（MCP 工具 self.eyes.set_character 切换，默认正常角色）：
//   normal    正常角色：只保留 10 种表情素材；服务端 21 个标准情绪词里被 v0.6 精简掉的
//             11 个按别名映射到保留的表情（见 NormalAsset）。
//   sharingan 写轮眼角色：三勾玉打底；情绪只映射到两个写轮眼专属表情（愉悦组 →
//             sharingan_happy，angry/furious → sharingan_angry），其余情绪和未知词回退
//             三勾玉；额外支持瞳术表情 mangekyo（万花筒）、eternal_mangekyo（永恒万花筒）、
//             rinnegan（轮回眼，正圆静止单帧）。
//   每次被叫醒（进入"连接中"）由显示类先把角色复位为 normal，再走唤醒应答。
//
// 优先级（高的在上）：
//   1. 临时表情  MCP 工具 self.eyes.set_expression 点的表情，以及唤醒应答
//   2. 序列演出  MCP 工具 self.eyes.play_sequence 播放的预置表情序列/瞳术演出的当前一步
//   3. 眼神跟随  basic_control 转向时看向那一侧，kGazeHoldMs 毫秒内有效
//   4. 姿态联动表情 舵机只读联动（挥手/举手/双臂举起/异常/低电/电量偏低）触发的短时表情
//   5. 姿态联动眼神 脖子转动带来的持续眼神方向（无时限，由联动任务刷新/回正）
//   6. 聆听中    设备正在听用户说话
//   7. 待机小动作 设备待命且无任何高优先级输入时的短暂微表情（到时回到下发情绪）
//   8. 下发的情绪（大模型挑的情绪词），没有就是当前角色的默认表情

#include <string>

namespace eye_expression {

// 没有任何情绪输入时显示的默认表情（正常角色）
inline constexpr const char* kDefault = "neutral";

// 角色名：self.eyes.set_character 的取值（小写）
inline constexpr const char* kCharacterNormal = "normal";
inline constexpr const char* kCharacterSharingan = "sharingan";

enum class Character { kNormal, kSharingan };

// 写轮眼角色的素材名：默认（也是聆听中）复用三勾玉，其余为写轮眼专属表情
inline constexpr const char* kSharinganDefault = "sharingan_3tomoe";
inline constexpr const char* kSharinganHappy = "sharingan_happy";
inline constexpr const char* kSharinganAngry = "sharingan_angry";
inline constexpr const char* kSharinganLookLeft = "sharingan_look_left";
inline constexpr const char* kSharinganLookRight = "sharingan_look_right";

// 写轮眼角色下可语音点名的三种瞳术表情（语义名与素材名相同）
inline constexpr const char* kMangekyo = "mangekyo";
inline constexpr const char* kEternalMangekyo = "eternal_mangekyo";
inline constexpr const char* kRinnegan = "rinnegan";

// 写轮眼角色下 angry 的别名：合并进同一个激进表情（sharingan_angry）
inline constexpr const char* kFurious = "furious";

// 状态联动用的表情名（正常角色素材；写轮眼角色由 Select 换成对应的 sharingan_* 素材）
inline constexpr const char* kListening = "listening";  // 聆听中：专注地看着对方
inline constexpr const char* kLookLeft = "look_left";    // 看向机器人自己的左侧
inline constexpr const char* kLookRight = "look_right";  // 看向机器人自己的右侧
inline constexpr const char* kWakeAck = "surprised";     // 唤醒应答：被叫醒时愣一下
inline constexpr int kWakeAckMs = 500;                   // 唤醒应答保持的时间
inline constexpr int kGazeHoldMs = 10000;                // 转向后眼神保持的时间

// 对话状态：显示类把小智的状态字翻译成这个（连接中、聆听中之外的一律算 kOther）
enum class Status { kOther, kConnecting, kListening };

// 眼神方向：按机器人自身的左右，与 basic_control 的 turn_left / turn_right 是同一套方向
inline constexpr int kGazeNone = 0;
inline constexpr int kGazeLeft = -1;
inline constexpr int kGazeRight = 1;

inline bool ParseCharacter(const std::string& name, Character* out) {
    if (name == kCharacterNormal) {
        if (out != nullptr) {
            *out = Character::kNormal;
        }
        return true;
    }
    if (name == kCharacterSharingan) {
        if (out != nullptr) {
            *out = Character::kSharingan;
        }
        return true;
    }
    return false;
}

inline const char* CharacterName(Character character) {
    return character == Character::kSharingan ? kCharacterSharingan : kCharacterNormal;
}

// 正常角色保留的 10 种表情素材名（self.eyes.set_expression 的说明只列这 10 个）
inline bool IsKeptEmotion(const std::string& name) {
    static constexpr const char* kEmotions[] = {
        "neutral", "happy", "sad",    "angry", "surprised",
        "thinking", "sleepy", "loving", "winking", "cool",
    };
    for (const char* emotion : kEmotions) {
        if (name == emotion) {
            return true;
        }
    }
    return false;
}

// 服务端 21 个标准情绪词里被精简掉的 11 个：不再单独出素材，仍按别名映射到保留的表情
inline bool IsLegacyEmotion(const std::string& name) {
    static constexpr const char* kEmotions[] = {
        "laughing", "funny", "silly", "delicious", "crying",     "shocked",
        "kissy",    "confident", "confused", "embarrassed", "relaxed",
    };
    for (const char* emotion : kEmotions) {
        if (name == emotion) {
            return true;
        }
    }
    return false;
}

// 21 个服务端标准情绪词（保留的 10 个 + 旧别名 11 个）：正常角色和写轮眼角色都接受，
// self.eyes.set_expression 也可以点名旧名（工具说明只列保留的 10 个）
inline bool IsStandardEmotion(const std::string& name) {
    return IsKeptEmotion(name) || IsLegacyEmotion(name);
}

// 服务端 21 个标准情绪词 -> 正常角色实际显示的素材名。
// 保留的 10 个原样返回；旧别名：laughing/funny/silly/delicious -> happy，crying -> sad，
// shocked -> surprised，kissy -> loving，confident -> cool，confused -> thinking，
// embarrassed/relaxed -> neutral。其他词（robot_2/gear/cloud_off 等本地词）原样返回，
// 由显示类回退 neutral。
inline std::string NormalAsset(const std::string& name) {
    if (name == "laughing" || name == "funny" || name == "silly" || name == "delicious") {
        return "happy";
    }
    if (name == "crying") {
        return "sad";
    }
    if (name == "shocked") {
        return "surprised";
    }
    if (name == "kissy") {
        return "loving";
    }
    if (name == "confident") {
        return "cool";
    }
    if (name == "confused") {
        return "thinking";
    }
    if (name == "embarrassed" || name == "relaxed") {
        return "neutral";
    }
    return name;
}

// 情绪词或写轮眼语义名 -> 写轮眼角色该显示的素材名。
// 只做两组映射：愉悦（happy/laughing/funny/silly/winking/delicious）以及激进
// （angry/furious）；其余标准情绪（含 surprised/shocked、sad/crying、loving/kissy 等）
// 和未知名字一律回退三勾玉（默认/平静）。
inline std::string SharinganAsset(const std::string& name) {
    if (name == "happy" || name == "laughing" || name == "funny" || name == "silly" ||
        name == "winking" || name == "delicious") {
        return kSharinganHappy;
    }
    if (name == "angry" || name == kFurious) {
        return kSharinganAngry;
    }
    if (name == kMangekyo) {
        return kMangekyo;
    }
    if (name == kEternalMangekyo) {
        return kEternalMangekyo;
    }
    if (name == kRinnegan) {
        return kRinnegan;
    }
    return kSharinganDefault;
}

// 当前角色下允许临时点名的语义表情 -> 最终素材名；不允许则返回空串。
// 正常角色认 21 个标准情绪词（保留 10 个 + 旧别名 11 个，统一用 NormalAsset 映射）；
// 写轮眼角色另认 furious 和三种瞳术表情。
// 内部素材名（sharingan_3tomoe 等）、状态表情名（listening/look_left 等）和已废弃的
// 一次性瞳术名都不允许点名。
inline std::string ResolveOverride(Character character, const std::string& expression) {
    if (character == Character::kNormal) {
        return IsStandardEmotion(expression) ? NormalAsset(expression) : std::string();
    }
    if (IsStandardEmotion(expression) || expression == kFurious) {
        return SharinganAsset(expression);
    }
    if (expression == kMangekyo || expression == kEternalMangekyo || expression == kRinnegan) {
        return expression;
    }
    return std::string();
}

struct State {
    std::string emotion;               // 最近一次下发到 SetEmotion 的情绪词（空 = 还没有）
    std::string override_expression;   // 生效中的临时表情（点的语义名或唤醒应答），空 = 没有
    std::string sequence_expression;   // 生效中的序列演出当前一步（语义名），空 = 没有序列
    std::string linkage_expression;    // 舵机只读联动触发的短时表情（标准情绪词），空 = 没有
    std::string idle_expression;       // 待机小动作的语义表情（标准情绪词），空 = 没有
    Status status = Status::kOther;    // 对话状态
    int gaze = kGazeNone;              // 生效中的手动眼神方向（basic_control 转向）
    int posture_gaze = kGazeNone;      // 脖子转动联动带来的持续眼神方向
    Character character = Character::kNormal;  // 当前角色；默认正常，被叫醒时由显示类复位
};

// 刚进入"连接中"（被叫醒、按键或手动开始聆听）时要不要愣一下。
// 只在收到状态字的那一刻判断；点了表情正在显示时不抢它的画面。
inline bool WantsWakeAck(const State& state) {
    return state.status == Status::kConnecting && state.override_expression.empty();
}

// 返回当前时刻该显示的素材名。正常角色：保留的 10 个表情按原名显示，旧别名按
// NormalAsset 映射到保留的表情；写轮眼角色返回 sharingan_* 素材名，或在写轮眼角色下
// 点名的瞳术表情素材名。
inline std::string Select(const State& state) {
    const bool sharingan = state.character == Character::kSharingan;
    if (!state.override_expression.empty()) {
        const std::string resolved = ResolveOverride(state.character, state.override_expression);
        if (!resolved.empty()) {
            return resolved;
        }
        // 不是当前角色允许点名的语义名：写轮眼角色回退三勾玉；正常角色原样返回（旧行为，
        // 由显示类回退 neutral）
        return sharingan ? std::string(kSharinganDefault) : NormalAsset(state.override_expression);
    }
    if (!state.sequence_expression.empty()) {
        const std::string resolved = ResolveOverride(state.character, state.sequence_expression);
        if (!resolved.empty()) {
            return resolved;
        }
        return sharingan ? std::string(kSharinganDefault) : NormalAsset(state.sequence_expression);
    }
    if (state.gaze != kGazeNone) {
        if (state.gaze < 0) {
            return sharingan ? kSharinganLookLeft : kLookLeft;
        }
        return sharingan ? kSharinganLookRight : kLookRight;
    }
    if (!state.linkage_expression.empty()) {
        const std::string resolved =
            ResolveOverride(state.character, state.linkage_expression);
        if (!resolved.empty()) {
            return resolved;
        }
        return sharingan ? std::string(kSharinganDefault)
                         : NormalAsset(state.linkage_expression);
    }
    if (state.posture_gaze != kGazeNone) {
        if (state.posture_gaze < 0) {
            return sharingan ? kSharinganLookLeft : kLookLeft;
        }
        return sharingan ? kSharinganLookRight : kLookRight;
    }
    if (state.status == Status::kListening) {
        return sharingan ? kSharinganDefault : kListening;
    }
    if (!state.idle_expression.empty()) {
        const std::string resolved = ResolveOverride(state.character, state.idle_expression);
        if (!resolved.empty()) {
            return resolved;
        }
        return sharingan ? std::string(kSharinganDefault) : NormalAsset(state.idle_expression);
    }
    if (sharingan) {
        return state.emotion.empty() ? std::string(kSharinganDefault) : SharinganAsset(state.emotion);
    }
    return state.emotion.empty() ? std::string(kDefault) : NormalAsset(state.emotion);
}

}  // namespace eye_expression

#endif  // EYE_EXPRESSION_H
