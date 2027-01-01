#ifndef IDLE_ACTIONS_H
#define IDLE_ACTIONS_H

// 待机小动作调度（纯逻辑，不依赖 ESP-IDF）：设备待命足够久且无任何高优先级输入时，
// 给出一个短暂的微表情，让双眼在待机时“有活着的感觉”。
//
// 规则：
//   - 连续满足待机条件满 kFirstDelayMs（20 秒）后触发第一次；之后每隔 kIntervalMs（30 秒）
//     触发一次；中途只要不满足条件就重新开始计时空闲等待。
//   - 本地时间有效（OTA 对时成功后）按时段挑选：
//       23:00–05:59 深夜 sleepy（打盹）
//       06:00–08:59 清晨 happy
//       12:00–13:59 午间 sleepy（午困）
//       18:00–22:59 傍晚 loving / happy 交替
//       其余白天   winking / thinking / happy 轮换
//   - 本地时间无效（未对时）时用开机计时的轮转顺序：
//       winking -> thinking -> happy -> loving -> sleepy
//   - 每次动作持续 kActionMs（1200ms），显示层到时会回到当前角色此刻该显示的表情。
//   - 小动作只是显示层的低优先级通道（低于聆听中、高于下发情绪），不播放提示音。

#include <cstdint>

namespace idle_actions {

inline constexpr uint32_t kFirstDelayMs = 20000;
inline constexpr uint32_t kIntervalMs = 30000;
inline constexpr int kActionMs = 1200;

struct Action {
    const char* expression = nullptr;  // nullptr 表示本拍没有动作
    int duration_ms = 0;
};

class Scheduler {
public:
    // now_ms 为开机单调时钟毫秒；allowed=false 表示当前不满足待机条件（会重置空闲计时）；
    // wall_clock_valid 为 true 时 hour（0–23）用于时段判断，否则走开机计时轮转。
    Action Tick(uint64_t now_ms, bool allowed, bool wall_clock_valid, int hour) {
        if (!allowed) {
            idle_ = false;
            next_due_ms_ = 0;
            return {};
        }
        if (!idle_) {
            idle_ = true;
            next_due_ms_ = now_ms + kFirstDelayMs;
            return {};
        }
        if (now_ms < next_due_ms_) {
            return {};
        }
        Action action;
        if (wall_clock_valid) {
            const int h = ((hour % 24) + 24) % 24;
            if (h >= 23 || h < 6) {
                action.expression = "sleepy";
            } else if (h >= 6 && h < 9) {
                action.expression = "happy";
            } else if (h >= 12 && h < 14) {
                action.expression = "sleepy";
            } else if (h >= 18 && h < 23) {
                action.expression = (rotation_ % 2 == 0) ? "loving" : "happy";
            } else {
                static constexpr const char* kDay[] = {"winking", "thinking", "happy"};
                action.expression = kDay[rotation_ % 3];
            }
        } else {
            static constexpr const char* kFallback[] = {
                "winking", "thinking", "happy", "loving", "sleepy",
            };
            action.expression = kFallback[rotation_ % 5];
        }
        action.duration_ms = kActionMs;
        rotation_++;
        next_due_ms_ = now_ms + kIntervalMs;
        return action;
    }

    // 重置空闲计时与轮转索引
    void Reset(uint64_t now_ms) {
        idle_ = false;
        next_due_ms_ = now_ms;
        rotation_ = 0;
    }

private:
    bool idle_ = false;
    uint64_t next_due_ms_ = 0;
    uint32_t rotation_ = 0;
};

}  // namespace idle_actions

#endif  // IDLE_ACTIONS_H
