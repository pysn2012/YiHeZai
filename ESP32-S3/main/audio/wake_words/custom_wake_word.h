#ifndef CUSTOM_WAKE_WORD_H
#define CUSTOM_WAKE_WORD_H

#include <sdkconfig.h>
#include <esp_attr.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_mn_iface.h>
#include <esp_mn_models.h>
#include <model_path.h>

#include <deque>
#include <string>
#include <vector>
#include <functional>
#include <mutex>
#include <condition_variable>
#include <atomic>

#include "audio_codec.h"
#include "wake_word.h"
#include "wake_word_audio_cache.h"

class CustomWakeWord : public WakeWord {
public:
    CustomWakeWord();
    ~CustomWakeWord();

    bool Initialize(AudioCodec* codec, srmodel_list_t* models_list);
    void Feed(const std::vector<int16_t>& data);
    // speech：前端 VAD 对这一帧的判断（true = 有语音）。没有 VAD 信息时传 true。
    // idle：true 表示设备处于待机监听（未在对话中）。诊断统计只计待机时的语音段。
    void FeedMono(const int16_t* data, size_t samples, bool speech = true, bool idle = true);
    void OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback);
    void Start();
    void Stop();
    size_t GetFeedSize();
    void EncodeWakeWordData();
    bool GetWakeWordOpus(std::vector<uint8_t>& opus);
    const std::string& GetLastDetectedWakeWord() const { return last_detected_wake_word_; }

private:
    struct Command {
        std::string command;
        std::string text;
        std::string action;
    };

    // multinet 相关成员变量
    esp_mn_iface_t* multinet_ = nullptr;
    model_iface_data_t* multinet_model_data_ = nullptr;
    srmodel_list_t *models_ = nullptr;
    bool owns_models_ = false;
    char* mn_name_ = nullptr;
    std::string language_ = "cn";
#ifdef CONFIG_CUSTOM_WAKE_WORD_DURATION_MS
    int duration_ = CONFIG_CUSTOM_WAKE_WORD_DURATION_MS;
#else
    int duration_ = 3000;
#endif
    float threshold_ = 0.2;
    std::deque<Command> commands_;
 
    std::function<void(const std::string& wake_word)> wake_word_detected_callback_;
    AudioCodec* codec_ = nullptr;
    std::string last_detected_wake_word_;
    std::atomic<bool> running_ = false;
    std::vector<int16_t> input_buffer_;
    std::mutex input_buffer_mutex_;

    TaskHandle_t wake_word_encode_task_ = nullptr;
    StaticTask_t* wake_word_encode_task_buffer_ = nullptr;
    StackType_t* wake_word_encode_task_stack_ = nullptr;
    WakeWordAudioCache wake_word_audio_cache_;
    std::deque<std::vector<uint8_t>> wake_word_opus_;
    std::mutex wake_word_mutex_;
    std::condition_variable wake_word_cv_;

    // ---- 解码窗口管理（见 FeedSamples 内的说明）----
    int window_age_ms_ = 0;        // 距离上一次清空解码状态已处理的音频时长
    int calm_ms_ = 0;              // 连续“安静”的时长
    float noise_floor_ = 200.0f;   // 环境底噪的峰值估计（int16 幅度）

    // ---- 唤醒支路的电平归一 ----
    float agc_env_ = 0.0f;         // 峰值包络（快起慢落）
    float agc_gain_ = 1.0f;        // 当前线性增益
    float agc_max_gain_ = 1.0f;    // 增益上限（线性）

    // ---- 诊断统计（每个打点周期清零）----
    int diag_elapsed_ms_ = 0;
    int diag_peak_max_ = 0;
    float diag_gain_min_ = 1.0f;
    float diag_gain_max_ = 1.0f;
    uint32_t diag_resyncs_ = 0;
    uint32_t diag_timeouts_ = 0;
    uint32_t diag_detect_max_us_ = 0;
    uint64_t diag_detect_sum_us_ = 0;
    uint32_t diag_chunks_ = 0;

    // ---- 语音段统计（不依赖 MultiNet 的结果字段，任何模型都可用）----
    int seg_voiced_ms_ = 0;        // 当前语音段里“有声”的累计时长；0 表示不在语音段中
    int seg_peak_ = 0;             // 当前语音段的峰值（增益前）
    uint32_t stat_wakes_ = 0;      // 开机以来待机状态下的唤醒次数
    uint32_t stat_no_wake_ = 0;    // 开机以来待机状态下“有一段语音但没有唤醒”的次数

    void FeedSamples(const int16_t* data, size_t samples, bool mono, bool speech, bool idle);
    void ResetDecodeWindow();
    void ApplyAgc(int16_t* chunk, int samples, int peak, int chunk_ms);
    void ReportDiag(int chunk_ms);
    void EndSpeechSegment();
    void ParseWakenetModelConfig();
};

#endif
