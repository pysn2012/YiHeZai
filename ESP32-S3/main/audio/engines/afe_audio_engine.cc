#include "afe_audio_engine.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <sstream>
#include <utility>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vadn_models.h>

#include "audio_service.h"
#include "wake_words/custom_wake_word.h"

#define TAG "AfeAudioEngine"

#if CONFIG_USE_AUDIO_PROCESSOR
static constexpr bool kUseAfeForVoiceProcessing = true;
#else
static constexpr bool kUseAfeForVoiceProcessing = false;
#endif

#if CONFIG_WAKE_WORD_AEC_ONLY_WHEN_PLAYING
static constexpr bool kWakeAecOnlyWhenPlaying = true;
#else
static constexpr bool kWakeAecOnlyWhenPlaying = false;
#endif

#if CONFIG_CONVERSATION_AEC_FULL_DUPLEX
static constexpr bool kConversationFullDuplexAec = true;
#else
static constexpr bool kConversationFullDuplexAec = false;
#endif

#if CONFIG_CUSTOM_WAKE_WORD_DUAL_MIC
static constexpr bool kWakeDualMicEnabled = true;
#else
static constexpr bool kWakeDualMicEnabled = false;
#endif

AfeAudioEngine::AfeAudioEngine() {
    event_group_ = xEventGroupCreate();
}

AfeAudioEngine::~AfeAudioEngine() {
    custom_wake_word_.reset();
    if (afe_data_ != nullptr) {
        afe_iface_->destroy(afe_data_);
    }
    if (wake_afe_data_ != nullptr) {
        wake_afe_iface_->destroy(wake_afe_data_);
    }
    if (wake_word_encode_task_stack_ != nullptr) {
        heap_caps_free(wake_word_encode_task_stack_);
    }
    if (wake_word_encode_task_buffer_ != nullptr) {
        heap_caps_free(wake_word_encode_task_buffer_);
    }
    if (owns_models_ && models_ != nullptr) {
        esp_srmodel_deinit(models_);
    }
    if (event_group_ != nullptr) {
        vEventGroupDelete(event_group_);
    }
}

bool AfeAudioEngine::Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) {
    if (afe_data_ != nullptr || (codec_ != nullptr && !kUseAfeForVoiceProcessing && wake_detector_ == WakeDetector::kNone)) {
        return true;
    }
    if (codec == nullptr) {
        ESP_LOGE(TAG, "Codec is null");
        return false;
    }

    codec_ = codec;
    frame_samples_ = frame_duration_ms * 16000 / 1000;
    output_buffer_.reserve(frame_samples_);

    if (models_list == nullptr) {
        models_ = esp_srmodel_init("model");
        owns_models_ = models_ != nullptr;
    } else {
        models_ = models_list;
    }

    char* wakenet_model_name = nullptr;
    char* multinet_model_name = nullptr;
    if (models_ != nullptr && models_->num > 0) {
        wakenet_model_name = esp_srmodel_filter(models_, ESP_WN_PREFIX, nullptr);
        multinet_model_name = esp_srmodel_filter(models_, ESP_MN_PREFIX, nullptr);
        for (int i = 0; i < models_->num; ++i) {
            ESP_LOGI(TAG, "Model %d: %s", i, models_->model_name[i]);
        }
    }

    if (multinet_model_name != nullptr) {
        wake_detector_ = WakeDetector::kMultiNet;
        custom_wake_word_ = std::make_unique<CustomWakeWord>();
        custom_wake_word_->OnWakeWordDetected([this](const std::string& wake_word) {
            last_detected_wake_word_ = wake_word;
            // 待机时唤醒：对话整段沿用这次唤醒所用的那一路麦克风
            if ((xEventGroupGetBits(event_group_) & kVoiceProcessingEnabled) == 0 &&
                wake_mic_channels_.size() > 1) {
                const int channel = wake_mic_channels_[wake_active_mic_.load()];
                const int previous = voice_mic_channel_.exchange(channel);
                if (previous != channel) {
                    ESP_LOGI(TAG, "Talk mic: ch%d -> ch%d (locked for this conversation)", previous, channel);
                }
            }
            xEventGroupClearBits(event_group_, kWakeWordEnabled);
            UpdateActiveState();
            if (wake_word_detected_callback_) {
                wake_word_detected_callback_(wake_word);
            }
        });
        if (!custom_wake_word_->Initialize(codec_, models_)) {
            ESP_LOGE(TAG, "Failed to initialize MultiNet wake-word detector");
            custom_wake_word_.reset();
            wake_detector_ = WakeDetector::kNone;
            return false;
        }
    } else if (wakenet_model_name != nullptr) {
        wake_detector_ = WakeDetector::kWakeNet;
        auto words = esp_srmodel_get_wake_words(models_, wakenet_model_name);
        if (words != nullptr) {
            std::stringstream stream(words);
            std::string word;
            while (std::getline(stream, word, ';')) {
                wake_words_.push_back(word);
            }
        }
#if CONFIG_SEND_WAKE_WORD_DATA
        if (!wake_word_audio_cache_.Initialize(16000 * 2)) {
            ESP_LOGW(TAG, "Wake-word audio upload disabled: PSRAM cache allocation failed");
        }
#endif
    }

    const bool needs_afe = kUseAfeForVoiceProcessing || wake_detector_ != WakeDetector::kNone;
    if (!needs_afe) {
        ESP_LOGI(TAG, "Initialized as raw engine because AFE features are disabled");
        return true;
    }

    int ref_num = codec_->input_reference() ? 1 : 0;
    // 编解码器给出了通道布局就直接用（例如双麦 + 参考的 "MRM"），否则按默认布局
    // “全部麦克风在前、参考在最后”生成
    std::string input_format = codec_->input_format();
    if (input_format.empty()) {
        for (int i = 0; i < codec_->input_channels() - ref_num; ++i) {
            input_format.push_back('M');
        }
        for (int i = 0; i < ref_num; ++i) {
            input_format.push_back('R');
        }
    }
    input_format_ = input_format;
    ESP_LOGI(TAG, "Input channel layout: %s", input_format_.c_str());

    // 对话前端只配第一路麦克风：把其余麦克风通道标成 N（未使用）。
    // 不这样做的话，全双工模式会对两路麦克风都做处理并启用盲源分离，开销更大。
    // 实际送进来的是哪一路由 Feed 决定：待机时按声音强度选，对话时锁定唤醒选中的那一路。
    std::string conversation_format = input_format;
    bool first_mic_seen = false;
    for (char& ch : conversation_format) {
        if (ch == 'M') {
            if (first_mic_seen) {
                ch = 'N';
            }
            first_mic_seen = true;
        }
    }

    char* vad_model_name = models_ == nullptr
        ? nullptr
        : esp_srmodel_filter(models_, ESP_VADN_PREFIX, nullptr);

    // 创建对话前端。回声消除在 feed() 里执行，也就是跑在 audio_input 任务（核 0）上。
    // 实测通话模式（VC + VOIP_HIGH_PERF）占单核约 60%，同核的 Opus 编解码任务被挤得
    // 交不出数据：播报卡顿、上行丢帧，空闲任务被饿到看门狗复位。ESP-SR 另有专为
    // 全双工对话设计的 FD 模式，官方基准里它的开销不到通话模式的一半，优先使用。
    auto create_conversation_afe = [&](afe_type_t type, aec_mode_t aec_mode) -> bool {
        afe_config_t* afe_config = afe_config_init(
            conversation_format.c_str(), models_, type, AFE_MODE_HIGH_PERF);
        if (afe_config == nullptr) {
            return false;
        }
        afe_config->aec_init = codec_->input_reference();
        afe_config->aec_mode = aec_mode;
        afe_config->aec_nlp_level = AEC_NLP_LEVEL_VERYAGGR;
        afe_config->se_init = false;
        afe_config->ns_init = false;
        afe_config->vad_init = kUseAfeForVoiceProcessing;
        afe_config->vad_mode = VAD_MODE_0;
        afe_config->vad_min_noise_ms = 100;
        if (vad_model_name != nullptr) {
            afe_config->vad_model_name = vad_model_name;
        }
        afe_config->wakenet_init = wake_detector_ == WakeDetector::kWakeNet;
        afe_config->wakenet_model_name = wake_detector_ == WakeDetector::kWakeNet
            ? wakenet_model_name
            : nullptr;
        afe_config->agc_init = false;
        afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

        afe_iface_ = esp_afe_handle_from_config(afe_config);
        afe_data_ = afe_iface_ != nullptr ? afe_iface_->create_from_config(afe_config) : nullptr;
        afe_config_free(afe_config);
        if (afe_iface_ == nullptr || afe_data_ == nullptr) {
            afe_iface_ = nullptr;
            afe_data_ = nullptr;
            return false;
        }
        return true;
    };

    const char* conversation_mode = "VC / AEC VOIP_HIGH_PERF";
    bool afe_created = false;
    if (kConversationFullDuplexAec && codec_->input_reference()) {
        afe_created = create_conversation_afe(AFE_TYPE_FD, AEC_MODE_FD_HIGH_PERF);
        if (afe_created) {
            conversation_mode = "FD / AEC FD_HIGH_PERF";
        } else {
            ESP_LOGW(TAG, "Full-duplex AFE unavailable, falling back to voice-communication mode");
        }
    }
    if (!afe_created) {
        afe_created = create_conversation_afe(AFE_TYPE_VC, AEC_MODE_VOIP_HIGH_PERF);
    }
    if (!afe_created) {
        ESP_LOGE(TAG, "Failed to create conversation AFE instance");
        return false;
    }
    ESP_LOGI(TAG, "Conversation AFE: %s, channels %s", conversation_mode,
             conversation_format.c_str());

    if (wake_detector_ == WakeDetector::kWakeNet) {
        afe_iface_->disable_wakenet(afe_data_);
    }
    if (codec_->input_reference()) {
        afe_iface_->disable_aec(afe_data_);
    }
    afe_iface_->print_pipeline(afe_data_);

    /* 钉核 1：先试钉核 0 实测失败——audio_input(8)/uart(5)/audio_output(4) 常驻
     * 核 0，afe(3) 排不上队，AFE FEED 环形缓冲溢出并饿死 IDLE0 触发看门狗。
     * AFE 是重 DSP（常态 WakeNet 推理、对话 AEC/VAD），需要保证调度的余量：
     * 核 1 常驻仅 taskLVGL(2)，afe(3) 数据就绪即可即时运行，只会短暂抢占
     * LVGL，眼睛动画由有界追帧吸收偶发迟到。 */
    BaseType_t task_created = xTaskCreatePinnedToCore([](void* arg) {
        auto* engine = static_cast<AfeAudioEngine*>(arg);
        engine->ProcessingTask();
        vTaskDelete(nullptr);
    }, "audio_afe", 4096, this, 3, &processing_task_, 1);
    if (task_created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create AFE processing task");
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }

    const char* detector = wake_detector_ == WakeDetector::kWakeNet
        ? "WakeNet"
        : (wake_detector_ == WakeDetector::kMultiNet ? "MultiNet" : "none");
    ESP_LOGI(TAG, "Initialized FD AFE, detector: %s, NS: off, feed: %d, fetch: %d",
        detector, afe_iface_->get_feed_chunksize(afe_data_), afe_iface_->get_fetch_chunksize(afe_data_));

    // 双麦克风：另建一个识别前端专供待机唤醒使用（两个前端都是单麦，选路在 Feed 里做）。
    // 建不起来不算致命错误，退回到单麦路径继续工作。
    const int mic_num = static_cast<int>(std::count(input_format.begin(), input_format.end(), 'M'));
    if (kWakeDualMicEnabled && wake_detector_ == WakeDetector::kMultiNet && mic_num >= 2) {
        if (!InitializeWakeAfe(input_format)) {
            ESP_LOGW(TAG, "Dual-mic wake front end unavailable, wake word uses the first microphone only");
        }
    }
    return true;
}

// 唤醒专用的识别前端：单麦克风 + 固件选路。
//
// 通话前端（AFE_TYPE_VC）被 ESP-SR 限定为单麦克风；待机唤醒另建一个识别前端
// （AFE_TYPE_SR），也只配一路麦克风：线性回声消除 → VAD，输出单通道，直接送 MultiNet。
// 板上有多路麦克风时，由 UpdateWakeMicSelection 按声音强度挑一路，换到第一路的位置再
// 喂进来。
//
// 不用 ESP-SR 的双麦阵列处理（BSS）：实测（2026-12-05）麦克风只接在 MIC2 上时，第二路
// 峰值 -7 dBFS，带 BSS 的前端输出却恒为第一路的底噪（-53 dBFS），MultiNet 收不到语音；
// 两个麦克风都接、对着 MIC2 说（第二路比第一路响 7～11 dB）时输出也仍是第一路的电平。
// 原先“没有 WakeNet 时自动输出信噪比高的一路”的假设不成立。
//
// 只在“监听唤醒词且未进入对话”时运行。对话期间的音频（送服务端的上行、对话中的
// 唤醒打断）仍由通话前端处理；通话前端也是单麦克风，Feed 把唤醒时选中的那一路送给它，
// 整段对话不再换路。
bool AfeAudioEngine::InitializeWakeAfe(const std::string& input_format) {
    // 前端只配第一路麦克风，其余麦克风通道标 N；选路在 Feed 里做
    std::string wake_format = input_format;
    bool first_mic_seen = false;
    for (char& ch : wake_format) {
        if (ch == 'M') {
            if (first_mic_seen) {
                ch = 'N';
            }
            first_mic_seen = true;
        }
    }
    afe_config_t* config = afe_config_init(
        wake_format.c_str(), models_, AFE_TYPE_SR, AFE_MODE_HIGH_PERF);
    if (config == nullptr) {
        ESP_LOGE(TAG, "Failed to create wake AFE configuration");
        return false;
    }
    config->aec_init = codec_->input_reference();
    config->aec_mode = AEC_MODE_SR_HIGH_PERF;   // 识别用的线性 AEC，不做非线性抑制
    config->se_init = false;                    // 单麦，不做阵列处理
    config->ns_init = false;
    config->vad_init = true;
    config->wakenet_init = false;               // 唤醒词由 MultiNet 负责
    config->wakenet_model_name = nullptr;
    config->wakenet_model_name_2 = nullptr;
    config->agc_init = false;                   // 电平归一在唤醒词模块里做
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

    wake_afe_iface_ = esp_afe_handle_from_config(config);
    if (wake_afe_iface_ != nullptr) {
        wake_afe_data_ = wake_afe_iface_->create_from_config(config);
    }
    afe_config_free(config);
    if (wake_afe_iface_ == nullptr || wake_afe_data_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create wake AFE instance");
        wake_afe_iface_ = nullptr;
        wake_afe_data_ = nullptr;
        return false;
    }
    wake_mic_channels_.clear();
    for (int i = 0; i < static_cast<int>(input_format.size()); ++i) {
        if (input_format[i] == 'M') {
            wake_mic_channels_.push_back(i);
        }
    }
    wake_active_mic_.store(0);
    voice_mic_channel_.store(wake_mic_channels_[0]);
    mic_noise_db_.assign(wake_mic_channels_.size(), 0.0f);
    // 选路要多留 lookahead 块，一次性预留好，避免运行中扩容
    wake_input_buffer_.reserve((kMicSelectLookahead + 1) *
        static_cast<size_t>(wake_afe_iface_->get_feed_chunksize(wake_afe_data_)) *
        codec_->input_channels());

    if (codec_->input_reference()) {
        wake_afe_iface_->disable_aec(wake_afe_data_);
    }
    wake_aec_enabled_ = false;
    wake_afe_iface_->print_pipeline(wake_afe_data_);

    // 与 audio_afe 同核同优先级：两者不会同时运行。MultiNet 推理在待机时跑在这个
    // 任务里，栈比 audio_afe 留得宽一些。
    BaseType_t task_created = xTaskCreatePinnedToCore([](void* arg) {
        auto* engine = static_cast<AfeAudioEngine*>(arg);
        engine->WakeProcessingTask();
        vTaskDelete(nullptr);
    }, "audio_wake_afe", 6144, this, 3, &wake_processing_task_, 1);
    if (task_created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create wake AFE processing task");
        wake_afe_iface_->destroy(wake_afe_data_);
        wake_afe_data_ = nullptr;
        wake_afe_iface_ = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "Initialized wake AFE (%s -> %s, mic select over %u mics), feed: %d x %d ch, fetch: %d",
        input_format.c_str(), wake_format.c_str(), (unsigned)wake_mic_channels_.size(),
        wake_afe_iface_->get_feed_chunksize(wake_afe_data_),
        wake_afe_iface_->get_feed_channel_num(wake_afe_data_),
        wake_afe_iface_->get_fetch_chunksize(wake_afe_data_));
    return true;
}

void AfeAudioEngine::ApplyWakePendingReset() {
    if (!wake_reset_pending_.exchange(false)) {
        return;
    }
    std::lock_guard<std::mutex> lock(wake_input_buffer_mutex_);
    wake_input_buffer_.clear();
    wake_afe_iface_->reset_buffer(wake_afe_data_);
}

// 把交织帧里 a、b 两个通道的位置对调（a == b 时不做任何事）
static void SwapMicChannel(int16_t* frames, size_t sample_count, size_t stride, int a, int b) {
    if (a == b) {
        return;
    }
    const size_t frame_count = sample_count / stride;
    for (size_t f = 0; f < frame_count; ++f) {
        std::swap(frames[f * stride + a], frames[f * stride + b]);
    }
}

// 待机唤醒的麦克风选路。唤醒前端是单麦的（只认第一路 'M'），这里比较各路麦克风每块
// “高出自身底噪多少”，把明显更高的一路换到第一路的位置。frames 起始处要有 lookahead 块
// 可读，只有第一块会被换位。只在 Feed 所在任务里调用，与 feed() 串行，不需要额外加锁。
//
// 防抖：决定第一块走哪一路时，连同它后面的 lookahead-1 块一起看。候选的一路要在窗口里
// 至少 kMicSelectVotesNeeded 块都“高出自身底噪 ≥10 dB、且比当前一路再高 ≥6 dB”才切换。
// 插拔、敲击麦克风产生的碰触噪声只持续一两块，凑不够票数，不会把选路带偏；人声一起头
// 就能连续多块满足条件，所以语音起始的第一块仍然按新的一路送出。代价是唤醒前端要等
// 窗口凑齐才能送数，比采集晚 (lookahead-1) 块（32 ms 一块）。
// lookahead == 1 时不防抖，按单块判定。
void AfeAudioEngine::UpdateWakeMicSelection(int16_t* frames, size_t block_samples, size_t lookahead) {
    const size_t mic_count = wake_mic_channels_.size();
    if (mic_count <= 1) {
        return;
    }
    const size_t stride = static_cast<size_t>(codec_->input_channels());
    const size_t active_index = wake_active_mic_.load();
    const int votes_needed = lookahead > 1 ? kMicSelectVotesNeeded : 1;

    // 每块各路的峰值电平
    float level_db[kMicSelectLookahead][kMaxLevelChannels];
    for (size_t b = 0; b < lookahead; ++b) {
        const int16_t* block = frames + b * block_samples;
        for (size_t k = 0; k < mic_count; ++k) {
            int peak = 0;
            for (size_t i = static_cast<size_t>(wake_mic_channels_[k]); i < block_samples; i += stride) {
                const int v = block[i];
                const int a = v < 0 ? -v : v;
                if (a > peak) {
                    peak = a;
                }
            }
            level_db[b][k] = 20.0f * log10f(std::max(peak, 1) / 32768.0f);
        }
    }

    // 底噪只随最新的一块更新（每块只会在它是最新块时更新一次）：低于估计值立即下移，
    // 高于时每块最多上升 0.02 dB（块长 32 ms 时约 0.6 dB/s），一段唤醒词不会把自己的底噪抬上去。
    for (size_t k = 0; k < mic_count; ++k) {
        const float db = level_db[lookahead - 1][k];
        if (db < mic_noise_db_[k]) {
            mic_noise_db_[k] = db;
        } else {
            mic_noise_db_[k] = std::min(db, mic_noise_db_[k] + 0.02f);
        }
    }

    // 投票：候选的一路在多少块里明显更响
    size_t best = active_index;
    int best_votes = 0;
    float best_above_noise = 0.0f;
    for (size_t k = 0; k < mic_count; ++k) {
        if (k == active_index) {
            continue;
        }
        int votes = 0;
        float top = -100.0f;
        for (size_t b = 0; b < lookahead; ++b) {
            const float above = level_db[b][k] - mic_noise_db_[k];
            const float active_above = level_db[b][active_index] - mic_noise_db_[active_index];
            if (above >= 10.0f && above - active_above >= 6.0f) {
                ++votes;
                top = std::max(top, above);
            }
        }
        if (votes >= votes_needed && top > best_above_noise) {
            best = k;
            best_votes = votes;
            best_above_noise = top;
        }
    }
    if (best != active_index) {
        ESP_LOGI(TAG, "Wake mic: ch%d -> ch%d (%d of %u blocks clearly louder, peak %.0f dB above noise)",
                 wake_mic_channels_[active_index], wake_mic_channels_[best], best_votes,
                 static_cast<unsigned>(lookahead), best_above_noise);
        wake_active_mic_.store(best);
    }

    SwapMicChannel(frames, block_samples, stride, wake_mic_channels_[0],
                    wake_mic_channels_[wake_active_mic_.load()]);
}

// 对话期间：整段对话固定用待机唤醒时选中的那一路麦克风
void AfeAudioEngine::ApplyVoiceMicSelection(int16_t* frames, size_t sample_count) {
    SwapMicChannel(frames, sample_count, static_cast<size_t>(codec_->input_channels()),
                   wake_mic_channels_[0], voice_mic_channel_.load());
}

// 结构与 ProcessingTask 相同：取数、复位、AEC 开关都只在这个任务里做，
// 避免与阻塞中的 fetch 并发操作同一个 AFE 实例。
void AfeAudioEngine::WakeProcessingTask() {
    while (true) {
        xEventGroupWaitBits(event_group_, kWakeAfeActive, pdFALSE, pdTRUE, portMAX_DELAY);
        ApplyWakePendingReset();
        if ((xEventGroupGetBits(event_group_) & kWakeAfeActive) == 0) {
            continue;
        }

        if (codec_->input_reference()) {
            // 唤醒前端的回声消除保持常开，不跟随扬声器状态开关。
            // 实测（2026-11-26，当时前端还带 BSS）：这里一旦 disable_aec，前端输出的电平
            // 看起来正常，但 MultiNet 完全识别不出内容（raw 恒为空，唤醒次数为 0）；AEC
            // 常开的版本唤醒正常。原因在 ESP-SR 内部，未进一步定位；改成单麦前端后没有
            // 重新验证关闭 AEC 的效果，待机时 AEC 的 CPU 开销在核 0 上有余量，保持常开。
            const bool want_aec = true;
            if (want_aec != wake_aec_enabled_) {
                wake_aec_enabled_ = want_aec;
                if (want_aec) {
                    wake_afe_iface_->enable_aec(wake_afe_data_);
                } else {
                    wake_afe_iface_->disable_aec(wake_afe_data_);
                }
                ESP_LOGI(TAG, "Wake AFE AEC %s", want_aec ? "on" : "off");
            }
        }

        const uint32_t generation = wake_generation_.load();
        auto* result = wake_afe_iface_->fetch_with_delay(wake_afe_data_, portMAX_DELAY);
        EventBits_t bits = xEventGroupGetBits(event_group_);
        if (generation != wake_generation_.load() || (bits & kWakeAfeActive) == 0) {
            // 停用再启用期间返回的旧帧：丢弃并复位
            ApplyWakePendingReset();
            continue;
        }
        if (result == nullptr || result->ret_value == ESP_FAIL) {
            if (result != nullptr) {
                ESP_LOGW(TAG, "Wake AFE fetch failed: %d", result->ret_value);
            }
            continue;
        }

        // 前端处理跟不上采集时，ESP-SR 自己会打印
        // "Ringbuffer of AFE(FEED) is full ..." 告警，这里不再另行判断。
        // （result->ringbuff_free_pct 是“空闲”比例，刚启动或处理顺畅时就是接近 1，
        //  不能当作占用率来告警。）

        if ((bits & kWakeWordEnabled) && custom_wake_word_) {
            // 唤醒前端只在待机监听时运行
            custom_wake_word_->FeedMono(
                result->data, result->data_size / sizeof(int16_t),
                result->vad_state == VAD_SPEECH, true);
        }
    }
}

void AfeAudioEngine::TrackInputLevels(const std::vector<int16_t>& data) {
#if CONFIG_AUDIO_INPUT_LEVEL_DIAG
    if (codec_ == nullptr) {
        return;
    }
    const int channels = std::min(codec_->input_channels(), kMaxLevelChannels);
    const size_t stride = codec_->input_channels();
    for (size_t i = 0; i + stride <= data.size(); i += stride) {
        for (int c = 0; c < channels; ++c) {
            int v = data[i + c];
            if (v < 0) {
                v = -v;
            }
            if (v > level_peak_[c]) {
                level_peak_[c] = v;
            }
        }
    }

    const uint32_t now_ms = esp_log_timestamp();
    if (now_ms - level_last_ms_ < 10000) {
        return;
    }
    level_last_ms_ = now_ms;
    // 每个通道最近 10 秒的峰值。M = 麦克风，R = 播放回采参考。
    // 对着设备说话时，各路 M 的读数应当接近（相差几 dB 以内）；
    // 某一路 M 长期贴近底噪说明那路麦克风没有信号。
    char line[96];
    int len = 0;
    for (int c = 0; c < channels && len < static_cast<int>(sizeof(line)); ++c) {
        const char role = c < static_cast<int>(input_format_.size()) ? input_format_[c] : '?';
        const float dbfs = 20.0f * log10f(std::max(level_peak_[c], 1) / 32768.0f);
        len += snprintf(line + len, sizeof(line) - len, " ch%d[%c]=%.1f", c, role, dbfs);
        level_peak_[c] = 0;
    }
    // wake= 待机唤醒所用的一路，talk= 对话锁定的一路（见 UpdateWakeMicSelection）
    if (wake_mic_channels_.size() > 1 && len > 0 && len < static_cast<int>(sizeof(line)) - 24) {
        len += snprintf(line + len, sizeof(line) - len, " wake=ch%d talk=ch%d",
                        wake_mic_channels_[wake_active_mic_.load()], voice_mic_channel_.load());
    }
    ESP_LOGI(TAG, "input peak (dBFS, 10 s):%s", line);
#else
    (void)data;
#endif
}

void AfeAudioEngine::Feed(std::vector<int16_t>&& data) {
    TrackInputLevels(data);
    EventBits_t bits = xEventGroupGetBits(event_group_);
    if ((bits & kVoiceProcessingEnabled) && !kUseAfeForVoiceProcessing) {
        OutputRawAudio(data);
    }
    if (wake_afe_data_ != nullptr && (bits & kWakeAfeActive)) {
        // 待机监听：全部通道（两路麦克风 + 参考）经选路后送给识别前端
        std::lock_guard<std::mutex> lock(wake_input_buffer_mutex_);
        if (xEventGroupGetBits(event_group_) & kWakeAfeActive) {
            wake_input_buffer_.insert(wake_input_buffer_.end(), data.begin(), data.end());
            const size_t block_size = static_cast<size_t>(wake_afe_iface_->get_feed_chunksize(wake_afe_data_)) *
                codec_->input_channels();
            // 多留 lookahead-1 块再决定第一块走哪一路（防抖），见 UpdateWakeMicSelection
            const size_t lookahead = wake_mic_channels_.size() > 1 ? kMicSelectLookahead : 1;
            while (wake_input_buffer_.size() >= lookahead * block_size) {
                UpdateWakeMicSelection(wake_input_buffer_.data(), block_size, lookahead);
                wake_afe_iface_->feed(wake_afe_data_, wake_input_buffer_.data());
                wake_input_buffer_.erase(wake_input_buffer_.begin(),
                                         wake_input_buffer_.begin() + block_size);
            }
        }
    }
    if (afe_data_ == nullptr || (bits & kAfeActive) == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    if ((xEventGroupGetBits(event_group_) & kAfeActive) == 0) {
        return;
    }
    if (wake_mic_channels_.size() > 1) {
        // 通话前端同样只认第一路 'M'：对话中用唤醒时锁定的那一路；
        // 没有独立的唤醒前端时，待机唤醒也由它负责，同样按声音强度选路。
        if (kUseAfeForVoiceProcessing && (bits & kVoiceProcessingEnabled)) {
            ApplyVoiceMicSelection(data.data(), data.size());
        } else {
            UpdateWakeMicSelection(data.data(), data.size(), 1);
        }
    }
    input_buffer_.insert(input_buffer_.end(), data.begin(), data.end());
    size_t chunk_size = afe_iface_->get_feed_chunksize(afe_data_) * codec_->input_channels();
    while (input_buffer_.size() >= chunk_size) {
        afe_iface_->feed(afe_data_, input_buffer_.data());
        input_buffer_.erase(input_buffer_.begin(), input_buffer_.begin() + chunk_size);
    }
}

void AfeAudioEngine::EnableWakeWordDetection(bool enable) {
    if (!HasWakeWord()) {
        return;
    }

    // WakeNet enable/disable on the AFE instance is applied by ProcessingTask
    // (see ApplyAfeControls), driven by the kWakeWordEnabled bit.
    if (enable) {
        if (wake_detector_ == WakeDetector::kMultiNet) {
            custom_wake_word_->Start();
        }
        xEventGroupSetBits(event_group_, kWakeWordEnabled);
    } else {
        xEventGroupClearBits(event_group_, kWakeWordEnabled);
        if (wake_detector_ == WakeDetector::kMultiNet) {
            custom_wake_word_->Stop();
        }
    }
    UpdateActiveState();
}

void AfeAudioEngine::EnableVoiceProcessing(bool enable) {
    if (enable) {
        xEventGroupSetBits(event_group_, kVoiceProcessingEnabled);
    } else {
        xEventGroupClearBits(event_group_, kVoiceProcessingEnabled);
        is_speaking_ = false;
    }
    UpdateActiveState();
}

void AfeAudioEngine::EnableDeviceAec(bool enable) {
    device_aec_enabled_.store(enable);
    if (enable && (codec_ == nullptr || !codec_->input_reference())) {
        ESP_LOGW(TAG, "Device AEC requires a playback reference channel");
    }
    UpdateAecState();
}

bool AfeAudioEngine::HasWakeWord() const {
    return wake_detector_ != WakeDetector::kNone;
}

bool AfeAudioEngine::IsWakeWordDetectionEnabled() const {
    return event_group_ != nullptr && (xEventGroupGetBits(event_group_) & kWakeWordEnabled) != 0;
}

bool AfeAudioEngine::IsVoiceProcessingEnabled() const {
    return event_group_ != nullptr && (xEventGroupGetBits(event_group_) & kVoiceProcessingEnabled) != 0;
}

size_t AfeAudioEngine::GetFeedSize() const {
    return afe_data_ == nullptr ? frame_samples_ : afe_iface_->get_feed_chunksize(afe_data_);
}

void AfeAudioEngine::OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) {
    wake_word_detected_callback_ = std::move(callback);
}

void AfeAudioEngine::OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) {
    output_callback_ = std::move(callback);
}

void AfeAudioEngine::OnVadStateChange(std::function<void(bool speaking)> callback) {
    vad_state_change_callback_ = std::move(callback);
}

void AfeAudioEngine::UpdateActiveState() {
    EventBits_t bits = xEventGroupGetBits(event_group_);
    const bool wake_enabled = (bits & kWakeWordEnabled) != 0;
    const bool voice_enabled =
        kUseAfeForVoiceProcessing && (bits & kVoiceProcessingEnabled) != 0;
    // 有双麦识别前端时：只监听唤醒词（未进入对话）由它负责；一旦进入对话，
    // 通话前端接管全部音频，包括对话期间的唤醒打断。两个前端不会同时运行。
    const bool wake_afe_active = wake_afe_data_ != nullptr && wake_enabled && !voice_enabled;
    const bool afe_active = afe_data_ != nullptr &&
        ((wake_enabled && !wake_afe_active) || voice_enabled);
    if (wake_afe_data_ != nullptr) {
        if (wake_afe_active) {
            xEventGroupSetBits(event_group_, kWakeAfeActive);
        } else {
            xEventGroupClearBits(event_group_, kWakeAfeActive);
            wake_generation_.fetch_add(1);
            std::lock_guard<std::mutex> lock(wake_input_buffer_mutex_);
            wake_input_buffer_.clear();
            // 复位交给 WakeProcessingTask（它拥有 fetch 一侧），理由同下
            wake_reset_pending_ = true;
        }
    }
    if (afe_active) {
        xEventGroupSetBits(event_group_, kAfeActive);
    } else {
        xEventGroupClearBits(event_group_, kAfeActive);
        control_generation_.fetch_add(1);
        std::lock_guard<std::mutex> lock(input_buffer_mutex_);
        input_buffer_.clear();
        if (afe_data_ != nullptr) {
            // Don't call reset_buffer() here: this runs in the main task while
            // ProcessingTask may be inside fetch_with_delay() on the same AFE
            // instance, and a concurrent reset corrupts the ring buffer state.
            // Defer the reset to ProcessingTask, which owns the fetch side.
            reset_pending_ = true;
        }
    }
    if ((bits & kVoiceProcessingEnabled) == 0) {
        // output_buffer_ is owned by the task that produces output frames,
        // so let that task clear it instead of racing with it here.
        output_reset_pending_ = true;
    }
    afe_control_dirty_ = true;
}

void AfeAudioEngine::UpdateAecState() {
    if (afe_data_ == nullptr || codec_ == nullptr || !codec_->input_reference()) {
        return;
    }
    afe_control_dirty_ = true;
}

void AfeAudioEngine::ApplyAfeControls() {
    EventBits_t bits = xEventGroupGetBits(event_group_);
    if (wake_detector_ == WakeDetector::kWakeNet) {
        if (bits & kWakeWordEnabled) {
            afe_iface_->enable_wakenet(afe_data_);
        } else {
            afe_iface_->disable_wakenet(afe_data_);
        }
    }
    if (codec_->input_reference()) {
        // 唤醒检测需要 AEC 的唯一原因是设备自己在出声（要能用唤醒词打断播放）。
        // 待机且没有任何声音在播时没有回声可消，而这里的 AEC 是通话模式并开了最强的
        // 非线性抑制，只会劣化送给唤醒模型的人声。所以仅在扬声器确实在出声时
        // （最近 1.5 秒内有数据写给扬声器，见 AudioCodec::IsPlaying）为唤醒检测启用 AEC。
        aec_output_active_ = codec_->IsPlaying();
        const bool wake_needs_aec = (bits & kWakeWordEnabled) &&
            (!kWakeAecOnlyWhenPlaying || aec_output_active_);
        const bool enable_aec = wake_needs_aec ||
            (device_aec_enabled_.load() && (bits & kVoiceProcessingEnabled));
        if (enable_aec) {
            afe_iface_->enable_aec(afe_data_);
        } else {
            afe_iface_->disable_aec(afe_data_);
        }
        if (enable_aec != aec_enabled_) {
            aec_enabled_ = enable_aec;
            ESP_LOGI(TAG, "AEC %s (speaker %s)", enable_aec ? "on" : "off",
                     aec_output_active_ ? "active" : "idle");
        }
    }
}

void AfeAudioEngine::ApplyPendingReset() {
    if (!reset_pending_.exchange(false)) {
        return;
    }
    // Discard audio recorded before (re)activation. Holding input_buffer_mutex_
    // serializes the reset against Feed(); fetch/reset both run in this task.
    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    input_buffer_.clear();
    afe_iface_->reset_buffer(afe_data_);
}

void AfeAudioEngine::ProcessingTask() {
    while (true) {
        xEventGroupWaitBits(event_group_, kAfeActive, pdFALSE, pdTRUE, portMAX_DELAY);
        ApplyPendingReset();
        if ((xEventGroupGetBits(event_group_) & kAfeActive) == 0) {
            continue;
        }
        if (kWakeAecOnlyWhenPlaying && codec_->input_reference() &&
            codec_->IsPlaying() != aec_output_active_) {
            // 扬声器输出刚开启或刚关闭：重新决定唤醒检测是否需要 AEC
            afe_control_dirty_ = true;
        }
        if (afe_control_dirty_.exchange(false)) {
            // WakeNet/AEC toggles are not safe against a concurrent fetch,
            // so they are applied here, in the task that owns the fetch side.
            ApplyAfeControls();
        }
        const uint32_t generation = control_generation_.load();
        auto* result = afe_iface_->fetch_with_delay(afe_data_, portMAX_DELAY);
        if (generation != control_generation_.load() ||
            (xEventGroupGetBits(event_group_) & kAfeActive) == 0) {
            // A disable/re-enable may make an old blocked fetch return after the
            // AFE is active again. Reset immediately and never process that frame.
            ApplyPendingReset();
            continue;
        }
        if (result == nullptr || result->ret_value == ESP_FAIL) {
            if (result != nullptr) {
                ESP_LOGW(TAG, "AFE fetch failed: %d", result->ret_value);
            }
            continue;
        }

        EventBits_t bits = xEventGroupGetBits(event_group_);
        if (bits & kWakeWordEnabled) {
            HandleWakeWordResult(result);
        }
        if (kUseAfeForVoiceProcessing && (bits & kVoiceProcessingEnabled)) {
            HandleVoiceResult(result);
        }
    }
}

void AfeAudioEngine::HandleWakeWordResult(const afe_fetch_result_t* result) {
    if (wake_detector_ == WakeDetector::kMultiNet) {
        // 通话前端：未开启语音处理（没有在对话）时才算待机
        const bool idle =
            (xEventGroupGetBits(event_group_) & kVoiceProcessingEnabled) == 0;
        custom_wake_word_->FeedMono(
            result->data, result->data_size / sizeof(int16_t),
            result->vad_state == VAD_SPEECH, idle);
        return;
    }

#if CONFIG_SEND_WAKE_WORD_DATA
    wake_word_audio_cache_.Store(result->data, result->data_size / sizeof(int16_t));
#endif
    if (result->wakeup_state != WAKENET_DETECTED) {
        return;
    }

    int model_index = result->wakenet_model_index - 1;
    if (model_index < 0 || model_index >= static_cast<int>(wake_words_.size())) {
        ESP_LOGE(TAG, "Invalid WakeNet model index: %d", result->wakenet_model_index);
        return;
    }

    last_detected_wake_word_ = wake_words_[model_index];
    xEventGroupClearBits(event_group_, kWakeWordEnabled);
    // UpdateActiveState marks the AFE controls dirty; the next loop iteration
    // of ProcessingTask disables WakeNet via ApplyAfeControls.
    UpdateActiveState();
    if (wake_word_detected_callback_) {
        wake_word_detected_callback_(last_detected_wake_word_);
    }
}

void AfeAudioEngine::HandleVoiceResult(const afe_fetch_result_t* result) {
    if (output_reset_pending_.exchange(false)) {
        output_buffer_.clear();
    }
    if (vad_state_change_callback_) {
        if (result->vad_state == VAD_SPEECH && !is_speaking_) {
            is_speaking_ = true;
            vad_state_change_callback_(true);
        } else if (result->vad_state == VAD_SILENCE && is_speaking_) {
            is_speaking_ = false;
            vad_state_change_callback_(false);
        }
    }
    if (!output_callback_) {
        return;
    }

    size_t samples = result->data_size / sizeof(int16_t);
    output_buffer_.insert(output_buffer_.end(), result->data, result->data + samples);
    while (output_buffer_.size() >= static_cast<size_t>(frame_samples_)) {
        if (output_buffer_.size() == static_cast<size_t>(frame_samples_)) {
            output_callback_(std::move(output_buffer_));
            output_buffer_.clear();
            output_buffer_.reserve(frame_samples_);
        } else {
            output_callback_(std::vector<int16_t>(
                output_buffer_.begin(), output_buffer_.begin() + frame_samples_));
            output_buffer_.erase(output_buffer_.begin(), output_buffer_.begin() + frame_samples_);
        }
    }
}

void AfeAudioEngine::OutputRawAudio(const std::vector<int16_t>& data) {
    if (!output_callback_ || codec_ == nullptr) {
        return;
    }
    if (output_reset_pending_.exchange(false)) {
        output_buffer_.clear();
    }
    const size_t channels = codec_->input_channels();
    if (channels <= 1) {
        output_buffer_.insert(output_buffer_.end(), data.begin(), data.end());
    } else {
        for (size_t i = 0; i < data.size(); i += channels) {
            output_buffer_.push_back(data[i]);
        }
    }
    while (output_buffer_.size() >= static_cast<size_t>(frame_samples_)) {
        output_callback_(std::vector<int16_t>(
            output_buffer_.begin(), output_buffer_.begin() + frame_samples_));
        output_buffer_.erase(output_buffer_.begin(), output_buffer_.begin() + frame_samples_);
    }
}

void AfeAudioEngine::EncodeWakeWordData() {
    if (wake_detector_ == WakeDetector::kMultiNet) {
        custom_wake_word_->EncodeWakeWordData();
        return;
    }
    if (wake_detector_ != WakeDetector::kWakeNet) {
        return;
    }

    const size_t stack_size = 4096 * 6;
    wake_word_opus_.clear();
    if (wake_word_encode_task_stack_ == nullptr) {
        wake_word_encode_task_stack_ = static_cast<StackType_t*>(
            heap_caps_malloc(stack_size, MALLOC_CAP_SPIRAM));
        assert(wake_word_encode_task_stack_ != nullptr);
    }
    if (wake_word_encode_task_buffer_ == nullptr) {
        wake_word_encode_task_buffer_ = static_cast<StaticTask_t*>(
            heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL));
        assert(wake_word_encode_task_buffer_ != nullptr);
    }

    wake_word_encode_task_ = xTaskCreateStatic([](void* arg) {
        auto* engine = static_cast<AfeAudioEngine*>(arg);
        auto start_time = esp_timer_get_time();
        esp_opus_enc_config_t opus_enc_cfg = AS_OPUS_ENC_CONFIG();
        void* encoder_handle = nullptr;
        auto ret = esp_opus_enc_open(&opus_enc_cfg, sizeof(esp_opus_enc_config_t), &encoder_handle);
        if (encoder_handle == nullptr) {
            ESP_LOGE(TAG, "Failed to create wake-word encoder: %d", ret);
            engine->wake_word_audio_cache_.Clear();
            {
                std::lock_guard<std::mutex> lock(engine->wake_word_mutex_);
                engine->wake_word_opus_.emplace_back();
                engine->wake_word_cv_.notify_all();
            }
            vTaskDelete(nullptr);
            return;
        }

        int frame_size = 0;
        int outbuf_size = 0;
        esp_opus_enc_get_frame_size(encoder_handle, &frame_size, &outbuf_size);
        frame_size /= sizeof(int16_t);
        int packets = 0;
        std::vector<int16_t> input(frame_size);
        esp_audio_enc_in_frame_t in = {};
        esp_audio_enc_out_frame_t out = {};

        const size_t cached_samples = engine->wake_word_audio_cache_.Size();
        for (size_t offset = 0;
             offset + static_cast<size_t>(frame_size) <= cached_samples;
             offset += frame_size) {
            if (engine->wake_word_audio_cache_.Read(
                    offset, input.data(), frame_size) != static_cast<size_t>(frame_size)) {
                break;
            }
            std::vector<uint8_t> opus_buf(outbuf_size);
            in.buffer = reinterpret_cast<uint8_t*>(input.data());
            in.len = frame_size * sizeof(int16_t);
            out.buffer = opus_buf.data();
            out.len = outbuf_size;
            out.encoded_bytes = 0;
            ret = esp_opus_enc_process(encoder_handle, &in, &out);
            if (ret == ESP_AUDIO_ERR_OK) {
                std::lock_guard<std::mutex> lock(engine->wake_word_mutex_);
                engine->wake_word_opus_.emplace_back(
                    opus_buf.data(), opus_buf.data() + out.encoded_bytes);
                engine->wake_word_cv_.notify_all();
                ++packets;
            } else {
                ESP_LOGE(TAG, "Failed to encode wake-word audio: %d", ret);
            }
        }

        engine->wake_word_audio_cache_.Clear();
        esp_opus_enc_close(encoder_handle);
        ESP_LOGI(TAG, "Encoded wake word into %d packets in %ld ms", packets,
            static_cast<long>((esp_timer_get_time() - start_time) / 1000));
        {
            std::lock_guard<std::mutex> lock(engine->wake_word_mutex_);
            engine->wake_word_opus_.emplace_back();
            engine->wake_word_cv_.notify_all();
        }
        vTaskDelete(nullptr);
    }, "encode_wake_word", stack_size, this, 2,
        wake_word_encode_task_stack_, wake_word_encode_task_buffer_);
}

bool AfeAudioEngine::GetWakeWordOpus(std::vector<uint8_t>& opus) {
    if (wake_detector_ == WakeDetector::kMultiNet) {
        return custom_wake_word_->GetWakeWordOpus(opus);
    }
    if (wake_detector_ != WakeDetector::kWakeNet) {
        return false;
    }
    std::unique_lock<std::mutex> lock(wake_word_mutex_);
    wake_word_cv_.wait(lock, [this]() { return !wake_word_opus_.empty(); });
    opus.swap(wake_word_opus_.front());
    wake_word_opus_.pop_front();
    return !opus.empty();
}
