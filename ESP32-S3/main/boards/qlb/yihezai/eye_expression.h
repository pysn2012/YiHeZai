#ifndef EYE_EXPRESSION_H
#define EYE_EXPRESSION_H

// 眼睛表情选择：根据各路输入决定两眼此刻该显示哪个表情。
//
// 纯逻辑，不依赖 ESP-IDF，可以在主机上编译和单元测试；yihezai_eye_display.cc 只负责
// 把选出的表情名喂给 ApplyEmotionEyes（查不到素材时那里会回退到 neutral）。

#include <string>

namespace eye_expression {

// 没有任何情绪输入时显示的默认表情
inline constexpr const char* kDefault = "neutral";

struct State {
    std::string emotion;               // 最近一次下发到 SetEmotion 的情绪词（空 = 还没有）
    std::string override_expression;   // 临时表情（MCP 工具 self.eyes.set_expression），空 = 没有生效中的
};

// 临时表情优先：生效期间不受下发情绪影响；清除后回到这期间最新一次下发的情绪。
inline std::string Select(const State& state) {
    if (!state.override_expression.empty()) {
        return state.override_expression;
    }
    return state.emotion.empty() ? std::string(kDefault) : state.emotion;
}

}  // namespace eye_expression

#endif  // EYE_EXPRESSION_H
