#include "custom_wake_word.h"
#include "audio_service.h"
#include "system_info.h"
#include "assets.h"

#include <algorithm>
#include <cmath>

#include <esp_log.h>
#include <esp_timer.h>
#include <esp_mn_iface.h>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <cJSON.h>

#define TAG "CustomWakeWord"

namespace {

constexpr int kSampleRate = 16000;
// 电平归一的目标峰值：-6 dBFS
constexpr float kAgcTargetPeak = 16422.0f;
// 增益回升的时间常数。取 1.6 s，保证一个唤醒词（不到 1 s）期间增益基本不变
constexpr float kAgcReleaseTauMs = 1600.0f;
// 连续安静这么久之后才允许清空解码窗口。
// ESP-SR 文档给出的 MultiNet 识别延时是“500 ms 以内”，也就是一句话说完后最多要再过
// 半秒才报出结果。这个值必须明显大于它，否则会在结果报出之前把解码状态清掉，
// 白白丢掉一次本该成功的唤醒。
constexpr int kResyncCalmMs = 1000;
constexpr int kDiagPeriodMs = 10000;
// 语音段：有声之后连续安静这么久视为一段结束。取值大于 MultiNet 的识别延时
// （500 ms 以内），保证该唤醒的在段结束前已经唤醒；又小于 kResyncCalmMs，
// 保证读取识别结果时解码状态还没被清空。
constexpr int kSegmentEndCalmMs = 700;
// 有声时长短于这个值的不算一段语音（碰撞声、按键声等）
constexpr int kSegmentMinVoicedMs = 300;

#if CONFIG_CUSTOM_WAKE_WORD_AGC
constexpr bool kAgcEnabled = true;
constexpr int kAgcMaxGainDb = CONFIG_CUSTOM_WAKE_WORD_AGC_MAX_GAIN_DB;
#else
constexpr bool kAgcEnabled = false;
constexpr int kAgcMaxGainDb = 0;
#endif

#if CONFIG_CUSTOM_WAKE_WORD_RESYNC_IN_SILENCE
constexpr bool kResyncEnabled = true;
#else
constexpr bool kResyncEnabled = false;
#endif

#if CONFIG_CUSTOM_WAKE_WORD_DIAG
constexpr bool kDiagEnabled = true;
#else
constexpr bool kDiagEnabled = false;
#endif

float ToDbfs(float amplitude) {
    return 20.0f * log10f(std::max(amplitude, 1.0f) / 32768.0f);
}

}  // namespace

CustomWakeWord::CustomWakeWord()
    : wake_word_opus_() {
}

CustomWakeWord::~CustomWakeWord() {
    if (multinet_model_data_ != nullptr && multinet_ != nullptr) {
        multinet_->destroy(multinet_model_data_);
        multinet_model_data_ = nullptr;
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
}

void CustomWakeWord::ParseWakenetModelConfig() {
    // Read index.json
    auto& assets = Assets::GetInstance();
    void* ptr = nullptr;
    size_t size = 0;
    if (!assets.GetAssetData("index.json", ptr, size)) {
        ESP_LOGE(TAG, "Failed to read index.json");
        return;
    }
    cJSON* root = cJSON_ParseWithLength(static_cast<char*>(ptr), size);
    if (root == nullptr) {
        ESP_LOGE(TAG, "Failed to parse index.json");
        return;
    }
    cJSON* multinet_model = cJSON_GetObjectItem(root, "multinet_model");
    if (cJSON_IsObject(multinet_model)) {
        cJSON* language = cJSON_GetObjectItem(multinet_model, "language");
        cJSON* duration = cJSON_GetObjectItem(multinet_model, "duration");
        cJSON* threshold = cJSON_GetObjectItem(multinet_model, "threshold");
        cJSON* commands = cJSON_GetObjectItem(multinet_model, "commands");
        if (cJSON_IsString(language)) {
            language_ = language->valuestring;
        }
        if (cJSON_IsNumber(duration)) {
            duration_ = duration->valueint;
        }
        if (cJSON_IsNumber(threshold)) {
            threshold_ = threshold->valuedouble;
        }
        if (cJSON_IsArray(commands)) {
            for (int i = 0; i < cJSON_GetArraySize(commands); i++) {
                cJSON* command = cJSON_GetArrayItem(commands, i);
                if (cJSON_IsObject(command)) {
                    cJSON* command_name = cJSON_GetObjectItem(command, "command");
                    cJSON* text = cJSON_GetObjectItem(command, "text");
                    cJSON* action = cJSON_GetObjectItem(command, "action");
                    if (cJSON_IsString(command_name) && cJSON_IsString(text) && cJSON_IsString(action)) {
                        commands_.push_back({command_name->valuestring, text->valuestring, action->valuestring});
                        ESP_LOGI(TAG, "Command: %s, Text: %s, Action: %s", command_name->valuestring, text->valuestring, action->valuestring);
                    }
                }
            }
        }
    }
    cJSON_Delete(root);
}


bool CustomWakeWord::Initialize(AudioCodec* codec, srmodel_list_t* models_list) {
    codec_ = codec;
    commands_.clear();

    if (models_list == nullptr) {
        language_ = "cn";
        models_ = esp_srmodel_init("model");
        owns_models_ = models_ != nullptr;
#ifdef CONFIG_CUSTOM_WAKE_WORD
        threshold_ = CONFIG_CUSTOM_WAKE_WORD_THRESHOLD / 100.0f;
        commands_.push_back({CONFIG_CUSTOM_WAKE_WORD, CONFIG_CUSTOM_WAKE_WORD_DISPLAY, "wake"});
#endif
    } else {
        models_ = models_list;
        ParseWakenetModelConfig();
    }

    if (models_ == nullptr || models_->num == -1) {
        ESP_LOGE(TAG, "Failed to initialize wakenet model");
        return false;
    }

    // 初始化 multinet (命令词识别)
    mn_name_ = esp_srmodel_filter(models_, ESP_MN_PREFIX, language_.c_str());
    if (mn_name_ == nullptr) {
        ESP_LOGW(TAG, "Language '%s' multinet not found, falling back to any multinet model", language_.c_str());
        mn_name_ = esp_srmodel_filter(models_, ESP_MN_PREFIX, NULL);
    }
    if (mn_name_ == nullptr) {
        ESP_LOGE(TAG, "Failed to initialize multinet, mn_name is nullptr");
        ESP_LOGI(TAG, "Please refer to https://pcn7cs20v8cr.feishu.cn/wiki/CpQjwQsCJiQSWSkYEvrcxcbVnwh to add custom wake word");
        return false;
    }

    multinet_ = esp_mn_handle_from_name(mn_name_);
    multinet_model_data_ = multinet_->create(mn_name_, duration_);
    multinet_->set_det_threshold(multinet_model_data_, threshold_);
    input_buffer_.reserve(multinet_->get_samp_chunksize(multinet_model_data_));
    esp_mn_commands_clear();
    for (int i = 0; i < commands_.size(); i++) {
        esp_mn_commands_add(i + 1, commands_[i].command.c_str());
    }
    esp_mn_commands_update();
    
    multinet_->print_active_speech_commands(multinet_model_data_);
    agc_max_gain_ = powf(10.0f, kAgcMaxGainDb / 20.0f);
    ESP_LOGI(TAG, "MultiNet %s, window %d ms, threshold %.2f, AGC %s (max +%d dB), resync %s",
             mn_name_, duration_, threshold_, kAgcEnabled ? "on" : "off", kAgcMaxGainDb,
             kResyncEnabled ? "on" : "off");
#if CONFIG_SEND_WAKE_WORD_DATA
    if (!wake_word_audio_cache_.Initialize(16000 * 2)) {
        ESP_LOGW(TAG, "Wake-word audio upload disabled: PSRAM cache allocation failed");
    }
#endif
    return true;
}

void CustomWakeWord::OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) {
    wake_word_detected_callback_ = callback;
}

void CustomWakeWord::Start() {
    // 与 FeedSamples 互斥：MultiNet 的 clean/detect 不能并发调用
    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    input_buffer_.clear();
    // 每次重新开始监听都从干净的解码状态起步，不带上一轮（例如设备自己刚播完的
    // 语音）留下的上下文和已经走掉一部分的超时计时
    ResetDecodeWindow();
    agc_env_ = 0.0f;
    agc_gain_ = 1.0f;
    seg_voiced_ms_ = 0;
    seg_peak_ = 0;
    running_ = true;
}

void CustomWakeWord::Stop() {
    running_ = false;

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    input_buffer_.clear();
}

void CustomWakeWord::Feed(const std::vector<int16_t>& data) {
    FeedSamples(data.data(), data.size(), false, true, true);
}

void CustomWakeWord::FeedMono(const int16_t* data, size_t samples, bool speech, bool idle) {
    FeedSamples(data, samples, true, speech, idle);
}

void CustomWakeWord::ResetDecodeWindow() {
    if (multinet_model_data_ != nullptr) {
        multinet_->clean(multinet_model_data_);
    }
    window_age_ms_ = 0;
    calm_ms_ = 0;
}

// 唤醒支路的电平归一。
//
// MultiNet 是按“前端处理后、电平已归一”的音频训练的（ESP-SR 的 AFE 为它专门提供过
// 把峰值拉到 -3/-6/-9 dB 的增益模式）。本机的 AFE 关闭了 AGC，麦克风是固定模拟增益，
// 1~3 米外说话时送进来的峰值远低于这个水平。这里只在唤醒支路上补一个慢速增益：
//   - 峰值包络快起慢落，增益 = 目标峰值 / 包络，限制在 [1, 上限]；
//   - 增益下降立即生效（本块峰值已知，不会削波），上升在块内线性过渡；
//   - 只放大不衰减，近讲时增益自然回到 1，相当于不处理。
// 上传给服务端的音频不经过这里。
void CustomWakeWord::ApplyAgc(int16_t* chunk, int samples, int peak, int chunk_ms) {
    if (!kAgcEnabled) {
        return;
    }
    const float release = expf(-static_cast<float>(chunk_ms) / kAgcReleaseTauMs);
    agc_env_ = std::max(static_cast<float>(peak), agc_env_ * release);
    float target_gain = kAgcTargetPeak / std::max(agc_env_, 1.0f);
    target_gain = std::min(std::max(target_gain, 1.0f), agc_max_gain_);

    const float start_gain = std::min(agc_gain_, target_gain);
    agc_gain_ = target_gain;
    diag_gain_min_ = std::min(diag_gain_min_, target_gain);
    diag_gain_max_ = std::max(diag_gain_max_, target_gain);
    if (start_gain <= 1.0f && target_gain <= 1.0f) {
        return;
    }

    const float step = (target_gain - start_gain) / samples;
    float gain = start_gain;
    for (int i = 0; i < samples; ++i) {
        float v = chunk[i] * gain;
        if (v > 32767.0f) {
            v = 32767.0f;
        } else if (v < -32768.0f) {
            v = -32768.0f;
        }
        chunk[i] = static_cast<int16_t>(lrintf(v));
        gain += step;
    }
}

void CustomWakeWord::ReportDiag(int chunk_ms) {
    if (!kDiagEnabled) {
        return;
    }
    diag_elapsed_ms_ += chunk_ms;
    if (diag_elapsed_ms_ < kDiagPeriodMs) {
        return;
    }
    // peak：本周期内送入 MultiNet 之前的最大峰值；noise：底噪峰值估计；
    // gain：本周期内增益的范围；resync/timeout：解码窗口被主动重置/超时重置的次数；
    // detect：单次推理的最长耗时（一块音频是 chunk 毫秒，超过它说明推理跟不上）；
    // stack：当前任务栈的历史最小剩余
    // detect：单次推理的平均/最长耗时。官方数据是 MultiNet7 在 ESP32-S3 上平均 11 ms。
    // wake / no_wake：开机以来待机状态下的累计次数（见 EndSpeechSegment 的说明）。
    ESP_LOGI(TAG,
             "diag: wake=%u no_wake=%u | peak=%.1f dBFS noise=%.1f dBFS gain=%.1f..%.1f dB "
             "resync=%u timeout=%u detect=avg %u / max %u ms (chunk %d ms) stack=%u",
             (unsigned)stat_wakes_, (unsigned)stat_no_wake_,
             ToDbfs(diag_peak_max_), ToDbfs(noise_floor_), 20.0f * log10f(diag_gain_min_),
             20.0f * log10f(diag_gain_max_), (unsigned)diag_resyncs_, (unsigned)diag_timeouts_,
             (unsigned)(diag_chunks_ > 0 ? diag_detect_sum_us_ / diag_chunks_ / 1000 : 0),
             (unsigned)(diag_detect_max_us_ / 1000), chunk_ms,
             (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    diag_detect_sum_us_ = 0;
    diag_chunks_ = 0;
    diag_elapsed_ms_ = 0;
    diag_peak_max_ = 0;
    diag_gain_min_ = agc_gain_;
    diag_gain_max_ = agc_gain_;
    diag_resyncs_ = 0;
    diag_timeouts_ = 0;
    diag_detect_max_us_ = 0;
}

// 一段语音结束而没有触发唤醒（诊断用）。
//
// 之前的失败记录依赖 MultiNet 结果里的 raw_string（不加命令词约束的自由解码文本），
// 实测只有 MultiNet7 会填这个字段，MultiNet6 始终为空，于是换模型后失败就看不见了。
// 这里改为自己跟踪语音段：待机时出现一段有声音频（VAD 判为语音，或音量明显高于
// 底噪），随后安静 kSegmentEndCalmMs 仍未唤醒，就记一次。时长、峰值、增益都是自己
// 算的，与模型无关；heard/raw 仅在模型提供时才有内容。
//
// 注意它统计的是“待机时任何一段没唤醒的语音”，不只是唤醒词：旁人说话、电视声、
// 设备自己还没播完的尾音都会被算进来。要得到唤醒成功率，需要在安静环境里只喊
// 唤醒词，然后用 wake / (wake + no_wake) 计算。
void CustomWakeWord::EndSpeechSegment() {
    const int voiced_ms = seg_voiced_ms_;
    const int peak = seg_peak_;
    seg_voiced_ms_ = 0;
    seg_peak_ = 0;
    if (!kDiagEnabled || voiced_ms < kSegmentMinVoicedMs) {
        return;
    }
    stat_no_wake_++;
    const char* heard = "";
    const char* raw = "";
    esp_mn_results_t* mn_result = multinet_->get_results(multinet_model_data_);
    if (mn_result != nullptr) {
        heard = mn_result->string;
        raw = mn_result->raw_string;
    }
    ESP_LOGI(TAG, "speech without wake #%u: voiced %d ms, peak=%.1f dBFS, gain=%.1f dB, "
                  "heard=[%s] raw=[%s] (wakes so far: %u)",
             (unsigned)stat_no_wake_, voiced_ms, ToDbfs(peak), 20.0f * log10f(agc_gain_),
             heard, raw, (unsigned)stat_wakes_);
}

void CustomWakeWord::FeedSamples(const int16_t* data, size_t samples, bool mono, bool speech,
                                 bool idle) {
    if (multinet_model_data_ == nullptr || data == nullptr || samples == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    // Check running state inside lock to avoid TOCTOU race with Stop()
    if (!running_) {
        return;
    }

    // If input channels is 2, we need to fetch the left channel data
    if (!mono && codec_->input_channels() > 1) {
        for (size_t i = 0; i < samples; i += codec_->input_channels()) {
            input_buffer_.push_back(data[i]);
        }
    } else {
        input_buffer_.insert(input_buffer_.end(), data, data + samples);
    }

    const int chunksize = multinet_->get_samp_chunksize(multinet_model_data_);
    const int chunk_ms = chunksize * 1000 / kSampleRate;
    while (input_buffer_.size() >= static_cast<size_t>(chunksize)) {
        int16_t* chunk = input_buffer_.data();
#if CONFIG_SEND_WAKE_WORD_DATA
        // 上传给服务端的唤醒音频保存原始电平（在增益处理之前）
        wake_word_audio_cache_.Store(chunk, chunksize);
#endif

        int peak = 0;
        for (int i = 0; i < chunksize; ++i) {
            int v = chunk[i];
            if (v < 0) {
                v = -v;
            }
            if (v > peak) {
                peak = v;
            }
        }
        diag_peak_max_ = std::max(diag_peak_max_, peak);

        // 底噪估计：最小值跟踪，遇到更小的峰值立即跟下去，否则每块缓慢回升约 2%
        if (peak < noise_floor_) {
            noise_floor_ = static_cast<float>(peak);
        } else {
            noise_floor_ = std::min(noise_floor_ * 1.02f + 1.0f, 32767.0f);
        }
        noise_floor_ = std::max(noise_floor_, 20.0f);

        // 解码窗口管理。
        //
        // MultiNet 每处理满 duration_ 的音频就报一次超时，随后必须清空解码状态。
        // 它本来是给“唤醒之后听一句命令”用的，这里拿来持续监听，唤醒词如果恰好跨在
        // 某次清空的时刻上，前半段就丢了，这一声就白喊。
        //
        // 对策：趁安静的时候主动清空。条件是
        //   - 前端 VAD 判为无语音，并且本块峰值贴近底噪（能量判据没有延迟，保证清空
        //     不会落在刚开口的那一块上）；
        //   - 这样的安静已持续 kResyncCalmMs；
        //   - 当前窗口已用掉一半以上（避免无意义地频繁清空）。
        // 清空发生在安静段，不丢任何语音；之后开口时窗口至少还剩一半时长，足够容纳
        // 一个唤醒词。环境一直嘈杂、等不到安静时，退回到原来的超时清空。
        const bool calm = !speech && peak <= noise_floor_ * 3.0f + 30.0f;
        calm_ms_ = calm ? calm_ms_ + chunk_ms : 0;
        window_age_ms_ += chunk_ms;
        // 语音段跟踪（只统计待机状态；对话中的说话不计入）
        if (!idle) {
            seg_voiced_ms_ = 0;
            seg_peak_ = 0;
        } else if (!calm) {
            seg_voiced_ms_ += chunk_ms;
            seg_peak_ = std::max(seg_peak_, peak);
        } else if (seg_voiced_ms_ > 0 && calm_ms_ >= kSegmentEndCalmMs) {
            EndSpeechSegment();
        }

        if (kResyncEnabled && calm_ms_ >= kResyncCalmMs && window_age_ms_ >= duration_ / 2) {
            ResetDecodeWindow();
            diag_resyncs_++;
        }

        ApplyAgc(chunk, chunksize, peak, chunk_ms);

        const int64_t detect_start = esp_timer_get_time();
        esp_mn_state_t mn_state = multinet_->detect(multinet_model_data_, chunk);
        const uint32_t detect_us = static_cast<uint32_t>(esp_timer_get_time() - detect_start);
        diag_detect_max_us_ = std::max(diag_detect_max_us_, detect_us);
        diag_detect_sum_us_ += detect_us;
        diag_chunks_++;

        if (mn_state == ESP_MN_STATE_DETECTED) {
            esp_mn_results_t *mn_result = multinet_->get_results(multinet_model_data_);
            if (idle && mn_result->num > 0) {
                stat_wakes_++;
            }
            // 这段语音已经唤醒，不再记为“没唤醒的语音段”
            seg_voiced_ms_ = 0;
            seg_peak_ = 0;
            for (int i = 0; i < mn_result->num && running_; i++) {
                // window：从上一次清空解码状态到报出结果经过的时长；
                // wake #：开机以来待机状态下第几次唤醒（对话中的打断不计）
                ESP_LOGI(TAG, "Custom wake word detected: command_id=%d, string=%s, prob=%f, "
                              "raw=[%s], window=%d ms, gain=%.1f dB, %s wake #%u",
                        mn_result->command_id[i], mn_result->string, mn_result->prob[i],
                        mn_result->raw_string, window_age_ms_, 20.0f * log10f(agc_gain_),
                        idle ? "idle" : "in-conversation", (unsigned)stat_wakes_);
                const int index = mn_result->command_id[i] - 1;
                if (index < 0 || index >= static_cast<int>(commands_.size())) {
                    continue;
                }
                auto& command = commands_[index];
                if (command.action == "wake") {
                    last_detected_wake_word_ = command.text;
                    running_ = false;
                    input_buffer_.clear();

                    if (wake_word_detected_callback_) {
                        wake_word_detected_callback_(last_detected_wake_word_);
                    }
                }
            }
            ResetDecodeWindow();
        } else if (mn_state == ESP_MN_STATE_TIMEOUT) {
            diag_timeouts_++;
            ResetDecodeWindow();
        }

        if (!running_) {
            break;
        }
        input_buffer_.erase(input_buffer_.begin(), input_buffer_.begin() + chunksize);
        ReportDiag(chunk_ms);
    }
}

size_t CustomWakeWord::GetFeedSize() {
    if (multinet_model_data_ == nullptr) {
        return 0;
    }
    return multinet_->get_samp_chunksize(multinet_model_data_);
}

void CustomWakeWord::EncodeWakeWordData() {
    const size_t stack_size = 4096 * 7;
    wake_word_opus_.clear();
    if (wake_word_encode_task_stack_ == nullptr) {
        wake_word_encode_task_stack_ = (StackType_t*)heap_caps_malloc(stack_size, MALLOC_CAP_SPIRAM);
        assert(wake_word_encode_task_stack_ != nullptr);
    }
    if (wake_word_encode_task_buffer_ == nullptr) {
        wake_word_encode_task_buffer_ = (StaticTask_t*)heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL);
        assert(wake_word_encode_task_buffer_ != nullptr);
    }

    wake_word_encode_task_ = xTaskCreateStatic([](void* arg) {
        auto this_ = (CustomWakeWord*)arg;
        {
            auto start_time = esp_timer_get_time();
            // Create encoder
            esp_opus_enc_config_t opus_enc_cfg = AS_OPUS_ENC_CONFIG();
            void* encoder_handle = nullptr;
            auto ret = esp_opus_enc_open(&opus_enc_cfg, sizeof(esp_opus_enc_config_t), &encoder_handle);
            if (encoder_handle == nullptr) {
                ESP_LOGE(TAG, "Failed to create audio encoder, error code: %d", ret);
                this_->wake_word_audio_cache_.Clear();
                std::lock_guard<std::mutex> lock(this_->wake_word_mutex_);
                this_->wake_word_opus_.push_back(std::vector<uint8_t>());
                this_->wake_word_cv_.notify_all();
                vTaskDelete(nullptr);
                return;
            }
            // Get frame size
            int frame_size = 0;
            int outbuf_size = 0;
            esp_opus_enc_get_frame_size(encoder_handle, &frame_size, &outbuf_size);
            frame_size = frame_size / sizeof(int16_t);
            // Encode all PCM data
            int packets = 0;
            std::vector<int16_t> in_buffer(frame_size);
            esp_audio_enc_in_frame_t in = {};
            esp_audio_enc_out_frame_t out = {};
            const size_t cached_samples = this_->wake_word_audio_cache_.Size();
            for (size_t offset = 0;
                 offset + static_cast<size_t>(frame_size) <= cached_samples;
                 offset += frame_size) {
                if (this_->wake_word_audio_cache_.Read(
                        offset, in_buffer.data(), frame_size) != static_cast<size_t>(frame_size)) {
                    break;
                }
                std::vector<uint8_t> opus_buf(outbuf_size);
                in.buffer = reinterpret_cast<uint8_t*>(in_buffer.data());
                in.len = frame_size * sizeof(int16_t);
                out.buffer = opus_buf.data();
                out.len = outbuf_size;
                out.encoded_bytes = 0;
                ret = esp_opus_enc_process(encoder_handle, &in, &out);
                if (ret == ESP_AUDIO_ERR_OK) {
                    std::lock_guard<std::mutex> lock(this_->wake_word_mutex_);
                    this_->wake_word_opus_.emplace_back(opus_buf.data(), opus_buf.data() + out.encoded_bytes);
                    this_->wake_word_cv_.notify_all();
                    packets++;
                } else {
                    ESP_LOGE(TAG, "Failed to encode audio, error code: %d", ret);
                }
            }
            this_->wake_word_audio_cache_.Clear();
            // Close encoder
            esp_opus_enc_close(encoder_handle);
            auto end_time = esp_timer_get_time();
            ESP_LOGI(TAG, "Encode wake word opus %d packets in %ld ms", packets, (long)((end_time - start_time) / 1000));

            std::lock_guard<std::mutex> lock(this_->wake_word_mutex_);
            this_->wake_word_opus_.push_back(std::vector<uint8_t>());
            this_->wake_word_cv_.notify_all();
        }
        vTaskDelete(NULL);
    }, "encode_wake_word", stack_size, this, 2, wake_word_encode_task_stack_, wake_word_encode_task_buffer_);
}

bool CustomWakeWord::GetWakeWordOpus(std::vector<uint8_t>& opus) {
    std::unique_lock<std::mutex> lock(wake_word_mutex_);
    wake_word_cv_.wait(lock, [this]() {
        return !wake_word_opus_.empty();
    });
    opus.swap(wake_word_opus_.front());
    wake_word_opus_.pop_front();
    return !opus.empty();
}
