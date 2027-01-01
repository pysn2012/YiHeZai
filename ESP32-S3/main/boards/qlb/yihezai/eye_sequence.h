#ifndef EYE_SEQUENCE_H
#define EYE_SEQUENCE_H

// 表情序列/写轮眼进化与瞳术口令演出的预置时间线（纯逻辑，不依赖 ESP-IDF）。
//
// 每个场景由若干步组成：每步一个语义表情名和持续毫秒数。显示类按角色用
// eye_expression::ResolveOverride 解析成语义对应的素材名，并在开始前校验每一步的
// <素材>_right.rle 都存在；不新增素材，也不接受任意脚本，只认这里的预置场景。
//
// 预置场景是 MCP 工具 self.eyes.play_sequence 的 scene 参数：
//   sharingan_evolution  写轮眼进化：写轮眼生气 -> 三勾玉 -> 万花筒 -> 永恒万花筒 -> 轮回眼
//   tsukuyomi            月读：万花筒 -> 三勾玉 -> 万花筒 -> 永恒万花筒 -> 轮回眼
//   amaterasu            天照：写轮眼生气 -> 万花筒 -> 永恒万花筒 -> 轮回眼
//   susanoo              须佐能乎：永恒万花筒 -> 轮回眼 -> 永恒万花筒 -> 写轮眼生气
//   rollercoaster        情绪过山车：开心 -> 生气 -> 难过 -> 惊讶 -> 喜欢
//   welcome              欢迎：开心 -> 眨眼 -> 喜欢
//   goodnight            晚安：困 -> 眨眼 -> 困
//
// 写轮眼/瞳术场景（前 4 个）播放期间强制切到写轮眼角色，自然播完恢复播放前的角色；
// 其余场景按播放前的角色映射。被叫醒、切换角色、点名新表情或播放新场景会中断演出。

#include <string>

namespace eye_sequence {

inline constexpr int kMaxSteps = 8;
inline constexpr int kMinStepMs = 50;

struct Step {
    const char* expression;  // 语义名（21 个标准情绪词 / furious / 三种瞳术之一）
    int duration_ms;
};

struct Plan {
    bool forces_sharingan;
    int step_count;
    const Step* steps;
};

enum class Scene {
    kNone = 0,
    kSharinganEvolution,
    kTsukuyomi,
    kAmaterasu,
    kSusanoo,
    kRollercoaster,
    kWelcome,
    kGoodnight,
};

inline constexpr Step kSharinganEvolutionSteps[] = {
    {"angry", 600},   // 写轮眼生气
    {"neutral", 700}, // 三勾玉
    {"mangekyo", 700},
    {"eternal_mangekyo", 800},
    {"rinnegan", 1200},
};
inline constexpr Step kTsukuyomiSteps[] = {
    {"mangekyo", 500},
    {"neutral", 250}, // 三勾玉
    {"mangekyo", 500},
    {"eternal_mangekyo", 700},
    {"rinnegan", 900},
};
inline constexpr Step kAmaterasuSteps[] = {
    {"angry", 400}, // 写轮眼生气
    {"mangekyo", 500},
    {"eternal_mangekyo", 600},
    {"rinnegan", 1000},
};
inline constexpr Step kSusanooSteps[] = {
    {"eternal_mangekyo", 600},
    {"rinnegan", 900},
    {"eternal_mangekyo", 600},
    {"angry", 600}, // 写轮眼生气
};
inline constexpr Step kRollercoasterSteps[] = {
    {"happy", 500},
    {"angry", 500},
    {"sad", 500},
    {"surprised", 600},
    {"loving", 700},
};
inline constexpr Step kWelcomeSteps[] = {
    {"happy", 500},
    {"winking", 600},
    {"loving", 800},
};
inline constexpr Step kGoodnightSteps[] = {
    {"sleepy", 1200},
    {"winking", 500},
    {"sleepy", 1500},
};

inline bool ParseScene(const std::string& name, Scene* out) {
    Scene scene = Scene::kNone;
    if (name == "sharingan_evolution") {
        scene = Scene::kSharinganEvolution;
    } else if (name == "tsukuyomi") {
        scene = Scene::kTsukuyomi;
    } else if (name == "amaterasu") {
        scene = Scene::kAmaterasu;
    } else if (name == "susanoo") {
        scene = Scene::kSusanoo;
    } else if (name == "rollercoaster") {
        scene = Scene::kRollercoaster;
    } else if (name == "welcome") {
        scene = Scene::kWelcome;
    } else if (name == "goodnight") {
        scene = Scene::kGoodnight;
    } else {
        return false;
    }
    if (out != nullptr) {
        *out = scene;
    }
    return true;
}

inline const char* SceneName(Scene scene) {
    switch (scene) {
        case Scene::kSharinganEvolution: return "sharingan_evolution";
        case Scene::kTsukuyomi: return "tsukuyomi";
        case Scene::kAmaterasu: return "amaterasu";
        case Scene::kSusanoo: return "susanoo";
        case Scene::kRollercoaster: return "rollercoaster";
        case Scene::kWelcome: return "welcome";
        case Scene::kGoodnight: return "goodnight";
        case Scene::kNone:
        default: return "none";
    }
}

inline bool SceneForcesSharingan(Scene scene) {
    return scene == Scene::kSharinganEvolution || scene == Scene::kTsukuyomi ||
           scene == Scene::kAmaterasu || scene == Scene::kSusanoo;
}

inline Plan GetPlan(Scene scene) {
    switch (scene) {
        case Scene::kSharinganEvolution:
            return {true, 5, kSharinganEvolutionSteps};
        case Scene::kTsukuyomi:
            return {true, 5, kTsukuyomiSteps};
        case Scene::kAmaterasu:
            return {true, 4, kAmaterasuSteps};
        case Scene::kSusanoo:
            return {true, 4, kSusanooSteps};
        case Scene::kRollercoaster:
            return {false, 5, kRollercoasterSteps};
        case Scene::kWelcome:
            return {false, 3, kWelcomeSteps};
        case Scene::kGoodnight:
            return {false, 3, kGoodnightSteps};
        case Scene::kNone:
        default:
            return {false, 0, nullptr};
    }
}

inline int TotalDurationMs(Scene scene) {
    const Plan plan = GetPlan(scene);
    int total = 0;
    for (int i = 0; i < plan.step_count; i++) {
        total += plan.steps[i].duration_ms;
    }
    return total;
}

}  // namespace eye_sequence

#endif  // EYE_SEQUENCE_H
