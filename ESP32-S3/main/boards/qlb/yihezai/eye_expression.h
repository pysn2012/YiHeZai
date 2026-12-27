#ifndef EYE_EXPRESSION_H
#define EYE_EXPRESSION_H

// 眼睛表情选择：根据各路输入决定两眼此刻该显示哪个表情。
//
// 纯逻辑，不依赖 ESP-IDF，可以在主机上编译和单元测试；yihezai_eye_display.cc 只负责
// 把选出的表情名喂给 ApplyEmotionEyes（查不到素材时那里会回退到 neutral）。
//
// 优先级（高的在上）：
//   1. 临时表情  MCP 工具 self.eyes.set_expression 点的表情，以及唤醒应答
//   2. 眼神跟随  basic_control 转向时看向那一侧，kGazeHoldMs 毫秒内有效
//   3. 聆听中    设备正在听用户说话
//   4. 下发的情绪（大模型挑的情绪词），没有就是 neutral

#include <string>

namespace eye_expression {

// 没有任何情绪输入时显示的默认表情
inline constexpr const char* kDefault = "neutral";

// 状态联动用的表情名：素材由 tools/gen_eyes.py 生成，命名与情绪素材相同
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

struct State {
    std::string emotion;               // 最近一次下发到 SetEmotion 的情绪词（空 = 还没有）
    std::string override_expression;   // 生效中的临时表情（点的表情或唤醒应答），空 = 没有
    Status status = Status::kOther;    // 对话状态
    int gaze = kGazeNone;              // 生效中的眼神方向
};

// 刚进入"连接中"（被叫醒、按键或手动开始聆听）时要不要愣一下。
// 只在收到状态字的那一刻判断；点了表情正在显示时不抢它的画面。
inline bool WantsWakeAck(const State& state) {
    return state.status == Status::kConnecting && state.override_expression.empty();
}

inline std::string Select(const State& state) {
    if (!state.override_expression.empty()) {
        return state.override_expression;
    }
    if (state.gaze != kGazeNone) {
        return state.gaze < 0 ? kLookLeft : kLookRight;
    }
    if (state.status == Status::kListening) {
        return kListening;
    }
    return state.emotion.empty() ? std::string(kDefault) : state.emotion;
}

}  // namespace eye_expression

#endif  // EYE_EXPRESSION_H
