#ifndef AFE_AUDIO_ENGINE_H
#define AFE_AUDIO_ENGINE_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <esp_afe_sr_models.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>

#include "audio_engine.h"
#include "wake_words/wake_word_audio_cache.h"

class CustomWakeWord;

class AfeAudioEngine : public AudioEngine {
public:
    AfeAudioEngine();
    ~AfeAudioEngine() override;

    bool Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) override;
    void Feed(std::vector<int16_t>&& data) override;

    void EnableWakeWordDetection(bool enable) override;
    void EnableVoiceProcessing(bool enable) override;
    void EnableDeviceAec(bool enable) override;

    bool HasWakeWord() const override;
    bool IsWakeWordDetectionEnabled() const override;
    bool IsVoiceProcessingEnabled() const override;
    bool IsAfeWakeWord() const override { return HasWakeWord(); }
    size_t GetFeedSize() const override;

    void OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) override;
    void OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) override;
    void OnVadStateChange(std::function<void(bool speaking)> callback) override;

    void EncodeWakeWordData() override;
    bool GetWakeWordOpus(std::vector<uint8_t>& opus) override;
    const std::string& GetLastDetectedWakeWord() const override { return last_detected_wake_word_; }

private:
    enum class WakeDetector {
        kNone,
        kWakeNet,
        kMultiNet,
    };

    static constexpr EventBits_t kWakeWordEnabled = 1 << 0;
    static constexpr EventBits_t kVoiceProcessingEnabled = 1 << 1;
    static constexpr EventBits_t kAfeActive = 1 << 2;
    // 唤醒专用的识别前端正在运行（与 kAfeActive 互斥）
    static constexpr EventBits_t kWakeAfeActive = 1 << 3;

    AudioCodec* codec_ = nullptr;
    srmodel_list_t* models_ = nullptr;
    bool owns_models_ = false;
    const esp_afe_sr_iface_t* afe_iface_ = nullptr;
    esp_afe_sr_data_t* afe_data_ = nullptr;
    EventGroupHandle_t event_group_ = nullptr;
    TaskHandle_t processing_task_ = nullptr;
    int frame_samples_ = 0;
    bool is_speaking_ = false;
    std::atomic<bool> device_aec_enabled_{false};
    // 上一次应用 AFE 控制时扬声器输出是否处于开启状态（仅 ProcessingTask 访问）
    bool aec_output_active_ = false;
    // 当前 AEC 是否开启（仅用于状态变化时打日志）
    bool aec_enabled_ = false;
    // Deferred AFE buffer reset, performed by ProcessingTask (see UpdateActiveState)
    std::atomic<bool> reset_pending_{false};
    // Deferred WakeNet/AEC toggles, applied by ProcessingTask (see ApplyAfeControls)
    std::atomic<bool> afe_control_dirty_{false};
    // Deferred output_buffer_ clear, performed by the output-producing task
    std::atomic<bool> output_reset_pending_{false};
    // Incremented whenever an active AFE session is invalidated. ProcessingTask
    // uses it to reject a fetch result produced before a disable/re-enable cycle.
    std::atomic<uint32_t> control_generation_{0};
    WakeDetector wake_detector_ = WakeDetector::kNone;

    std::unique_ptr<CustomWakeWord> custom_wake_word_;
    std::vector<std::string> wake_words_;
    std::string last_detected_wake_word_;
    std::vector<int16_t> input_buffer_;
    std::vector<int16_t> output_buffer_;
    std::mutex input_buffer_mutex_;

    // ---- 唤醒专用的识别前端（AFE_TYPE_SR，单麦 + 麦克风选路）----
    // 仅在“只监听唤醒词、未进入对话”时运行；进入对话后由上面的通话前端接管。
    const esp_afe_sr_iface_t* wake_afe_iface_ = nullptr;
    esp_afe_sr_data_t* wake_afe_data_ = nullptr;
    TaskHandle_t wake_processing_task_ = nullptr;
    std::vector<int16_t> wake_input_buffer_;
    std::mutex wake_input_buffer_mutex_;
    std::atomic<bool> wake_reset_pending_{false};
    std::atomic<uint32_t> wake_generation_{0};
    bool wake_aec_enabled_ = false;      // 仅 WakeProcessingTask 访问

    // ---- 麦克风选路（按声音强度在两路麦克风之间选一路）----
    // 两个前端都只处理 input_format_ 里的第一路 'M'。这里比较各路麦克风每块“高出自身底噪
    // 多少”，把明显更高的一路换到第一路的位置再送进前端。
    std::vector<int> wake_mic_channels_;   // 全部麦克风通道在交织帧里的下标
    std::atomic<size_t> wake_active_mic_{0};   // wake_mic_channels_ 的下标，仅 Feed 所在任务写
    std::vector<float> mic_noise_db_;      // 每路麦克风的底噪估计（快降慢升），仅 Feed 所在任务访问
    // 选路防抖：决定一块走哪一路时要连看 kMicSelectLookahead 块，候选的一路至少要在
    // kMicSelectVotesNeeded 块里都明显更响才切换（见 UpdateWakeMicSelection）
    static constexpr size_t kMicSelectLookahead = 4;
    static constexpr int kMicSelectVotesNeeded = 3;
    // 对话期间锁定的麦克风通道：待机唤醒时选中的那一路，整段对话不再变
    std::atomic<int> voice_mic_channel_{0};

    std::function<void(const std::string&)> wake_word_detected_callback_;
    std::function<void(std::vector<int16_t>&&)> output_callback_;
    std::function<void(bool)> vad_state_change_callback_;

    TaskHandle_t wake_word_encode_task_ = nullptr;
    StaticTask_t* wake_word_encode_task_buffer_ = nullptr;
    StackType_t* wake_word_encode_task_stack_ = nullptr;
    WakeWordAudioCache wake_word_audio_cache_;
    std::deque<std::vector<uint8_t>> wake_word_opus_;
    std::mutex wake_word_mutex_;
    std::condition_variable wake_word_cv_;

    // ---- 逐通道输入电平统计（诊断用，仅 Feed 所在任务访问）----
    static constexpr int kMaxLevelChannels = 4;
    std::string input_format_;
    int level_peak_[kMaxLevelChannels] = {};
    uint32_t level_last_ms_ = 0;

    void TrackInputLevels(const std::vector<int16_t>& data);
    void ProcessingTask();
    void UpdateActiveState();
    void UpdateAecState();
    void ApplyAfeControls();
    void ApplyPendingReset();
    bool InitializeWakeAfe(const std::string& input_format);
    void WakeProcessingTask();
    void ApplyWakePendingReset();
    void UpdateWakeMicSelection(int16_t* frames, size_t block_samples, size_t lookahead);
    void ApplyVoiceMicSelection(int16_t* frames, size_t sample_count);
    void OutputRawAudio(const std::vector<int16_t>& data);
    void HandleWakeWordResult(const afe_fetch_result_t* result);
    void HandleVoiceResult(const afe_fetch_result_t* result);
};

#endif
