#ifndef YIHEZAI_EYE_DISPLAY_H
#define YIHEZAI_EYE_DISPLAY_H

#include "display/lcd_display.h"
#include "eye_expression.h"
#include "eye_gif.h"
#include "eye_sequence.h"

#include <esp_timer.h>
#include <cstdint>
#include <string>

class SecondaryDisplay;  // 前向声明，实现里 include

/**
 * 主屏（观众视角右眼）：继承 SpiLcdDisplay 复用小智显示框架（panel/锁/主题/事件）。
 *
 * 开机即眼（2026-11-23 方案 A）：SetupUI 构建完整小智 chrome（保证框架对象有效）
 * 后立即闩锁进入眼模式——双眼从上电起就是眼睛动画，不再有 ~40s 白底文字期
 * （原"首次待命才切眼"的两阶段设计已废弃）。
 *
 * 必须人看的系统信息（激活码/配网热点+网址/OTA 进度/服务器错误）改走眼模式
 * 通知条（eye_notification_，挂 screen 顶层的独立 label，不依赖被隐藏的
 * status_bar_）：
 *   - ShowNotification → 按调用方时长显示后自动隐藏
 *   - SetChatMessage(role="system")（Application::Alert 的消息通道）→ 持久显示
 *   - SetStatus("待命")（DismissAlert）或任一对话消息到达 → 清除
 * 普通状态字（聆听中/说话中）与对话字幕不上屏，但"连接中/聆听中"会联动表情（唤醒应答、
 * 聆听中）；SetEmotion 按情绪词切双眼 GIF。
 * 临时表情（SetExpressionOverride，MCP 工具 self.eyes.set_expression 用）和眼神跟随
 * （SetMotionGaze，basic_control 转向用）都有时限，到时自动回到此刻该显示的表情；
 * 该显示哪个表情由 eye_expression.h 决定。
 *
 * 角色（SetCharacter，MCP 工具 self.eyes.set_character 用）：normal（默认，正常角色）
 * 与 sharingan（写轮眼角色）。每次被叫醒（SetStatus 进入"连接中"）先把角色复位为
 * normal 再走唤醒应答；切换角色会清掉正在生效的临时表情。
 */
class YiHezaiEyeDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;  // 沿用 (io,panel,w,h,ox,oy,mx,my,sxy) 构造签名

    void SetupUI() override;
    void SetStatus(const char* status) override;
    void SetChatMessage(const char* role, const char* content) override;
    void SetEmotion(const char* emotion) override;
    void ShowNotification(const char* notification, int duration_ms) override;
    void ShowNotification(const std::string& notification, int duration_ms) override;
    void ClearChatMessages() override;
    void SetPreviewImage(std::unique_ptr<LvglImage> image) override {}  // 眼睛屏不显示预览图

    // 注入副屏（板构造里、副屏 SetupUI 之后调用）：镜像转发与双眼同步切眼睛用
    void SetSecondary(SecondaryDisplay* secondary) { secondary_ = secondary; }

    // 把面板从"无声无息变黑"中拉回：重发初始化序列 + 属性 + DISPON 并整屏重绘。
    // 用于面板被杂散 DISPOFF/SLPIN 或电源毛刺内部复位后的人工/自愈恢复。
    void RevivePanel();

    // 临时指定表情（主线程调用，例如 MCP 工具回调）：立即切到 expression 并保持
    // duration_ms 毫秒（<=0 则一直保持到被替换），期间下发的情绪不打断它，到时回到
    // 当前角色此刻该显示的表情。expression 是语义名：正常角色接受 21 个标准情绪词
    // （保留的 10 个 + 旧别名 11 个，旧别名映射到保留的表情）；写轮眼角色另接受
    // furious 和三种瞳术表情（mangekyo / eternal_mangekyo / rinnegan）。不接受的名字、
    // 或对应素材不存在时返回 false 且不改变显示。
    bool SetExpressionOverride(const std::string& expression, int duration_ms);

    // 切换角色（主线程调用，MCP 工具 self.eyes.set_character 回调）：character 取
    // normal / sharingan。切换成功会清掉正在生效的临时表情、重排到期定时器并刷新双眼；
    // 已经是该角色时不动画面（也不打断临时表情）。无效名字返回 false 且不改变显示。
    bool SetCharacter(const std::string& character);

    // 眼神跟随（主线程调用，basic_control 回调用）：direction 取 eye_expression 的
    // kGazeLeft / kGazeRight，机器人转向时看向要转的那一侧；0（停止、前进后退）立即回正。
    // 转向后没有后续命令时，保持 eye_expression::kGazeHoldMs 毫秒自动回正。
    void SetMotionGaze(int direction);

    // 姿态联动眼神（主线程或只读联动任务调用）：direction 取 eye_expression 的
    // kGazeLeft / kGazeRight，0 回正。与 SetMotionGaze 分开存放，手动转向眼神优先，
    // 且不设自动到期（由联动任务在脖子回正或联动关闭时清除）。
    void SetPostureGaze(int direction);

    // 姿态联动触发的短时表情（只读联动任务调用）：只接受服务端标准情绪词（含 11 个
    // 旧别名），按当前角色映射成素材（写轮眼下 happy/winking -> sharingan_happy，
    // 其余标准词 -> 三勾玉）；立即显示 duration_ms 毫秒（<=0 则保持到替换/清除）。
    // 优先级低于临时表情和手动眼神、高于脖子联动眼神、聆听中和下发情绪；到时自动回到
    // 此刻该显示的表情。
    bool SetLinkageReaction(const std::string& expression, int duration_ms);

    // 清掉姿态联动短时表情并立即刷新（没有时不动画面）
    void ClearLinkageReaction();

    // 播放预置表情序列/瞳术演出（主线程调用，MCP 工具 self.eyes.play_sequence 用）：
    // scene 取 eye_sequence::SceneName() 的预置名。开始前校验每一步在当前角色（写轮眼/
    // 瞳术场景强制 sharingan）下都能解析且素材存在，否则返回 false 且不改变显示。
    // 成功会清掉临时表情/待机小动作并立即播放第一步；写轮眼/瞳术场景播完恢复播放前的
    // 角色，其余场景保持当前角色。被叫醒、切换角色、点名新表情或播放新场景会中断演出。
    bool PlaySequence(const std::string& scene);

    // 待机小动作入口（只读联动任务经主任务调用）：设备待命且显示层没有任何高优先级
    // 输入（临时表情、序列演出、姿态联动表情/眼神、手动眼神、聆听中）时才接受；只认
    // 21 个服务端标准情绪词并按当前角色映射、校验素材存在。立即显示 duration_ms 毫秒，
    // 到时自动回到此刻该显示的表情；条件不满足或名字非法返回 false 且不改画面。
    bool SetIdleExpression(const std::string& expression, int duration_ms);

    // 当前是否满足待机小动作的前置条件（供任务侧/测试查询；只读，短暂持锁）
    bool CanShowIdleExpression();

private:
    // 隐藏 chrome、铺底色、启动右眼 GIF、建眼模式通知条，并带动副屏同步切换
    void EnterEyeMode();

    // 按 expression_state_ 算出该显示的表情并应用（需已持锁）
    void RefreshEyes();

    // 设置临时表情并开始计时（需已持锁）：素材不存在时返回 false 且不改变显示
    bool SetOverrideLocked(const std::string& expression, int duration_ms);

    // 取消序列演出（需已持锁）：restore_character=true 时恢复播放前的角色（自然播完），
    // false 时保留当前角色（被叫醒统一复位、被新表情/角色切换/新序列打断）
    void ClearSequenceLocked(bool restore_character);

    // 清掉待机小动作通道及其截止时刻（需已持锁）
    void ClearIdleLocked();

    // 临时表情、眼神、联动表情、序列步骤、待机小动作各有截止时刻：取最早的排一次性
    // 定时器（需已持锁）
    void ScheduleExpiry();
    void ExpireDueExpressions();  // 到期定时器的回调里调用，自行持锁

    // 表情 -> 双眼动画切换（需已持锁）：按文件名查 assets 分区的
    // emotions/<表情>_right|_left.rle。正常角色未收录的情绪回退 neutral；写轮眼角色
    // 缺失的素材按 sharingan_3tomoe -> neutral 回退；都查不到则保持现状
    void ApplyEmotionEyes(const std::string& emotion);

    // 眼模式系统通知条：显示文本并置顶；duration_ms>0 到时自动隐藏，<=0 持久
    void ShowEyeNotification(const char* text, int duration_ms);
    void HideEyeNotification();

    EyeGif eye_gif_;
    SecondaryDisplay* secondary_ = nullptr;
    bool eye_mode_ = false;  // 一次性闩锁：进入眼睛模式后不再回退
    std::string current_emotion_;  // 当前播放的情绪（去重，避免重复重建画布）
    eye_expression::State expression_state_;  // 下发的情绪、临时表情、状态、眼神、角色；仅持锁访问
    int64_t override_deadline_us_ = 0;        // 临时表情的截止时刻（esp_timer 时间）；仅持锁访问
    int64_t gaze_deadline_us_ = 0;            // 眼神跟随的截止时刻（esp_timer 时间）；仅持锁访问
    int64_t linkage_deadline_us_ = 0;         // 姿态联动短时表情的截止时刻；仅持锁访问
    int64_t idle_deadline_us_ = 0;            // 待机小动作的截止时刻；仅持锁访问
    bool standby_ = false;                    // 最近一次状态字是否为待命（仅此时允许待机小动作）；仅持锁访问
    eye_sequence::Scene sequence_scene_ = eye_sequence::Scene::kNone;  // 生效中的序列；仅持锁访问
    int sequence_step_ = 0;                   // 当前步骤下标；仅持锁访问
    int64_t sequence_step_deadline_us_ = 0;   // 当前步骤截止时刻；仅持锁访问
    eye_expression::Character sequence_previous_character_ =
        eye_expression::Character::kNormal;   // 序列开始前的角色（播完恢复）；仅持锁访问
    lv_obj_t* eye_notification_ = nullptr;      // 挂 screen 的独立通知条
    esp_timer_handle_t eye_notif_timer_ = nullptr;  // 通知自动隐藏定时器
    esp_timer_handle_t expiry_timer_ = nullptr;     // 临时表情/眼神到时清除的定时器
};

#endif  // YIHEZAI_EYE_DISPLAY_H
