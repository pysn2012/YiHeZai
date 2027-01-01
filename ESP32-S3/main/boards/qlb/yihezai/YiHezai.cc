#include "application.h"
#include "assets/lang_config.h"
#include "button.h"
#include "codecs/box_audio_codec.h"
#include "config.h"
#include "display/lcd_display.h"
#include "eye_sequence.h"
#include "idle_actions.h"
#include "mcp_server.h"
#include "secondary_display.h"
#include "servo_linkage.h"
#include "wifi_board.h"
#include "yihezai_eye_display.h"

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_gc9a01.h>  // 官方 gc9a01 头文件
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <string_view>
#include <misc/lv_timer.h>

#include <vector>

#include "robot_driver.h"

#define TAG "yi_he_zai"

// 眼睛表情清单：self.eyes.set_expression 的参数说明和出错提示共用。
// 名字必须与 tools/gen_eyes.py 的保留情绪表、assets/emotions/<名字>_right.rle 一致。
// 正常角色保留这 10 种情绪（旧版 21 个词里被精简掉的 11 个仍接受，由 eye_expression.h
// 的别名表映射到保留的表情）；写轮眼角色下的额外取值见 set_expression 工具描述。
static constexpr char kExpressionHelp[] =
    "neutral 平静, happy 开心, sad 难过, angry 生气, surprised 惊讶, thinking 思考, "
    "sleepy 困, loving 喜欢, winking 眨一只眼, cool 酷";

// 只读姿态联动轮询参数（毫秒）：任务每 50ms 看一次缓存；超过 100ms 没有新状态帧就
// 发一帧非阻塞 GET_STATUS；还没有任何状态帧时每 200ms 探一次。
static constexpr int kRobotLinkageLoopMs = 50;
static constexpr int kRobotLinkagePollMs = 100;
static constexpr int kRobotLinkageIdlePollMs = 200;

static servo_linkage::Input MakeLinkageInput(const robot_state_t& state) {
    servo_linkage::Input in;
    in.valid = state.valid;
    in.has_arm[0] = state.has_servo[0];
    in.arm_d0[0] = state.servo_angle[0];
    in.has_arm[1] = state.has_servo[1];
    in.arm_d0[1] = state.servo_angle[1];
    in.has_neck_pitch = state.has_servo[2];
    in.neck_pitch_d0 = state.servo_angle[2];
    in.has_neck_yaw = state.has_servo[3];
    in.neck_yaw_d0 = state.servo_angle[3];
    in.has_status = true;
    in.status = state.status;
    in.error_code = state.error_code;
    in.has_battery = state.has_battery;
    in.battery_percent = state.battery_percent;
    return in;
}

static const char* LinkageEventChinese(servo_linkage::Event event) {
    switch (event) {
        case servo_linkage::Event::kWave: return "挥手";
        case servo_linkage::Event::kArmRaised: return "单手举起";
        case servo_linkage::Event::kBothArmsUp: return "双手举起";
        case servo_linkage::Event::kFault: return "异常提醒";
        case servo_linkage::Event::kLowBattery: return "低电提醒";
        case servo_linkage::Event::kBatteryWarn: return "电量偏低提醒";
        case servo_linkage::Event::kNone:
        default: return "无";
    }
}

static const char* LinkageGazeChinese(int gaze) {
    if (gaze < 0) {
        return "看左侧";
    }
    if (gaze > 0) {
        return "看右侧";
    }
    return "居中";
}

static std::string_view LinkageSoundAsset(servo_linkage::Sound sound) {
    switch (sound) {
        case servo_linkage::Sound::kPopup: return Lang::Sounds::OGG_POPUP;
        case servo_linkage::Sound::kSuccess: return Lang::Sounds::OGG_SUCCESS;
        case servo_linkage::Sound::kExclamation: return Lang::Sounds::OGG_EXCLAMATION;
        case servo_linkage::Sound::kLowBattery: return Lang::Sounds::OGG_LOW_BATTERY;
        case servo_linkage::Sound::kNone:
        default: return {};
    }
}

// 表情序列场景的提示音（只在主任务、待命且播放空闲时响，规则与姿态联动一致）
static std::string_view SceneSoundAsset(eye_sequence::Scene scene) {
    switch (scene) {
        case eye_sequence::Scene::kSharinganEvolution:
        case eye_sequence::Scene::kTsukuyomi:
        case eye_sequence::Scene::kAmaterasu:
            return Lang::Sounds::OGG_EXCLAMATION;
        case eye_sequence::Scene::kSusanoo:
            return Lang::Sounds::OGG_SUCCESS;
        case eye_sequence::Scene::kRollercoaster:
        case eye_sequence::Scene::kWelcome:
            return Lang::Sounds::OGG_POPUP;
        case eye_sequence::Scene::kGoodnight:
        case eye_sequence::Scene::kNone:
        default:
            return {};
    }
}

// 系统时间是否已通过 OTA server_time 对时（未对时是 1970 年）；有效时输出本地小时 0–23
static bool IdleWallClock(int* hour_out) {
    const time_t now = time(nullptr);
    if (now < 1700000000) {  // 2023-11-15 左右，未对时的默认时间远小于它
        return false;
    }
    struct tm local_tm = {};
    if (localtime_r(&now, &local_tm) == nullptr) {
        return false;
    }
    if (hour_out != nullptr) {
        *hour_out = local_tm.tm_hour;
    }
    return true;
}

class YiHezai : public WifiBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_;
    Button boot_button_;
    YiHezaiEyeDisplay* display_;
    SecondaryDisplay* secondary_display_ = nullptr;  // 副屏（左眼），独立于 Application 框架
    esp_lcd_panel_handle_t panel1_ = nullptr;        // 右眼面板句柄（keep-alive / revive 用）
    esp_lcd_panel_handle_t panel2_ = nullptr;        // 左眼面板句柄
    lv_timer_t* keepalive_timer_ = nullptr;          // 周期重发 DISPON，挡杂散关屏命令

    // 只读姿态联动：只消费 robot_driver 缓存的状态帧，不发送任何舵机控制命令。
    servo_linkage::Linkage posture_linkage_;
    mutable std::mutex linkage_mutex_;               // 保护 posture_linkage_ 与 linkage_enabled_
    bool linkage_enabled_ = true;
    idle_actions::Scheduler idle_scheduler_;         // 待机小动作调度（仅联动任务访问）

    // I2C初始化
    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags =
                {
                    .enable_internal_pullup = 1,
                },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));
    }

    // SPI初始化（用于显示屏）
    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_CLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    // 按钮初始化
    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

    // 双屏显示屏初始化（双眼 GC9A01，共享 SPI2 总线，仅 CS 不同）
    void InitializeDisplay() {
        // GPIO9 是 strapping pin，作为副屏 CS 前先使能内部上拉，防启动期总线争用
        gpio_pullup_en(GPIO_NUM_9);

        // --- 两组 panel_io，仅 CS 不同，复用同一条 SPI2_HOST 总线（不再 spi_bus_initialize）---
        esp_lcd_panel_io_handle_t panel_io1 = nullptr;
        esp_lcd_panel_io_handle_t panel_io2 = nullptr;
        esp_lcd_panel_io_spi_config_t io1 = {};
        io1.cs_gpio_num = DISPLAY_CS_PIN;  // GPIO10，主屏/右眼
        io1.dc_gpio_num = DISPLAY_DC_PIN;
        io1.spi_mode = DISPLAY_SPI_MODE;
        io1.pclk_hz = 80 * 1000 * 1000;  // 双屏共享总线,提时钟缩短单笔传输占用(GC9A01 支持 80MHz)
        io1.trans_queue_depth = 10;
        io1.lcd_cmd_bits = 8;
        io1.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io1, &panel_io1));

        esp_lcd_panel_io_spi_config_t io2 = io1;  // 复制，仅 CS 不同
        io2.cs_gpio_num = DISPLAY_CS2_PIN;        // GPIO9，副屏/左眼
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io2, &panel_io2));

        // --- 两块 GC9A01：共享 DC/RST，各自独立 CS（句柄存成员 panel1_/panel2_）---
        esp_lcd_panel_dev_config_t pc1 = {};
        pc1.reset_gpio_num = DISPLAY_RST_PIN;  // 主屏 panel1 统一管理共享 RST
        pc1.rgb_ele_order = DISPLAY_RGB_ORDER;
        pc1.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(panel_io1, &pc1, &panel1_));

        esp_lcd_panel_dev_config_t pc2 = {};
        pc2.reset_gpio_num = GPIO_NUM_NC;  // 关键：副屏不重复管理共享 RST
        pc2.rgb_ele_order = DISPLAY_RGB_ORDER;
        pc2.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(panel_io2, &pc2, &panel2_));

        // 共享 RST=GPIO18，对 panel1_ reset 一次即可同时复位两块屏；不再单独 reset panel2_
        // （其 reset_gpio_num=NC），然后各自 init（独立 CS，命令隔离）
        esp_lcd_panel_reset(panel1_);
        esp_lcd_panel_init(panel1_);
        esp_lcd_panel_init(panel2_);
        esp_lcd_panel_invert_color(panel1_, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_invert_color(panel2_, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel1_, DISPLAY_SWAP_XY);
        esp_lcd_panel_swap_xy(panel2_, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel1_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_mirror(panel2_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel1_, true);
        esp_lcd_panel_disp_on_off(panel2_, true);

        // 给副屏铺底色：必须在下方 new YiHezaiEyeDisplay（其基类 SpiLcdDisplay 构造会启动 LVGL
        // 刷新任务）之前完成。 否则这里的裸 SPI 操作会和 LVGL 任务对主屏的刷新同时占用共享 SPI2
        // 总线，触发 spi_hal_setup_trans assert (spi_ll_get_running_cmd(hw) == 0) 导致反复重启。
        // 深色 0x101010 的 RGB565（(2<<11)|(2<<5)|2）：开机即眼模式下 LVGL 首帧
        // 是深色眼背景，铺深色避免白->深闪一下。
        {
            const uint16_t dark = (2 << 11) | (2 << 5) | 2;  // 0x1042
            std::vector<uint16_t> line(DISPLAY_WIDTH, dark);
            for (int y = 0; y < DISPLAY_HEIGHT; y++) {
                esp_lcd_panel_draw_bitmap(panel2_, 0, y, DISPLAY_WIDTH, y + 1, line.data());
            }
        }

        // 先建主屏：SpiLcdDisplay 构造做 lv_init + lvgl_port_init + lvgl_port_add_disp
        // （全局唯一一次 port 初始化），默认 display = 主屏
        display_ = new YiHezaiEyeDisplay(panel_io1, panel1_, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                         DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                         DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY,
                                         /*swap_bytes=*/false);  // 素材已预交换为屏端字节序

        // 再建副屏：只调 lvgl_port_add_disp（绝不能走 SpiLcdDisplay，会二次 init port）
        // 构造内部已 save/restore 默认 display，Application 后续仍命中主屏
        secondary_display_ =
            new SecondaryDisplay(panel_io2, panel2_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_MIRROR_X,
                                 DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
        secondary_display_->SetupUI();
        // 注入副屏：主屏转发状态/提示语（启动期镜像），并在首次进入待命时带动
        // 双眼同步切 GIF（必须在副屏 SetupUI 之后，镜像控件才已就绪）
        display_->SetSecondary(secondary_display_);

        // --- 显示 keep-alive：周期向双眼重发 DISPON(0x29) ---
        // 现象：进入待命一段时间后单眼（右眼）无声无息变黑——日志/调度/总线全部正常，
        // 且背光(GPIO38 单路驱动双眼)与 RST(GPIO18 双屏共享)任一被触发都会双眼齐黑，
        // 可排除软件与板级走线。结论：面板本体被杂散 DISPOFF/SLPIN 或电源毛刺内部
        // 复位（GC9A01 复位默认即 sleep + display off，中招后永不自愈）。
        // 每 10s 在 LVGL 任务上下文重发 DISPON（与同步 flush 天然串行，总线安全），
        // 杂散 DISPOFF 最坏 10s 自愈；面板复位/SLPIN 场景由 self.display.revive 完整恢复。
        {
            DisplayLockGuard lock(display_);  // 创建 lv_timer 必须持 LVGL 锁
            keepalive_timer_ = lv_timer_create(
                [](lv_timer_t* t) {
                    auto* self = static_cast<YiHezai*>(lv_timer_get_user_data(t));
                    if (self->panel1_ != nullptr) {
                        esp_lcd_panel_disp_on_off(self->panel1_, true);
                    }
                    if (self->panel2_ != nullptr) {
                        esp_lcd_panel_disp_on_off(self->panel2_, true);
                    }
                },
                10 * 1000, this);
        }
    }

    // ---- 只读姿态联动：任务更新 + 把结果送到显示/音频通道 ----
    // 调用方需已持有 linkage_mutex_（保证关闭联动/校准与任务应用结果不会交叉）。
    void ApplyLinkageOutput(const servo_linkage::Output& out) {
        if (display_ == nullptr) {
            return;
        }
        if (out.gaze_changed) {
            display_->SetPostureGaze(out.gaze);
        }
        if (out.event == servo_linkage::Event::kNone) {
            return;
        }
        ESP_LOGI(TAG, "posture linkage event=%s expression=%s sound=%s",
                 servo_linkage::EventName(out.event),
                 out.expression ? out.expression : "",
                 servo_linkage::SoundName(out.sound));
        if (out.expression != nullptr && out.expression[0] != '\0') {
            display_->SetLinkageReaction(out.expression, out.duration_ms);
        }
        if (out.sound != servo_linkage::Sound::kNone) {
            const std::string_view sound = LinkageSoundAsset(out.sound);
            if (!sound.empty()) {
                // 提示音只走主任务且只在待命、播放空闲时响，避免打断对话/唤醒应答。
                Application::GetInstance().Schedule([sound]() {
                    auto& app = Application::GetInstance();
                    if (app.GetDeviceState() != kDeviceStateIdle) {
                        return;
                    }
                    if (!app.GetAudioService().IsPlaybackIdle()) {
                        return;
                    }
                    app.PlaySound(sound);
                });
            }
        }
    }

    void PostureLinkageLoop() {
        uint32_t last_seq = 0;
        int64_t last_rx_ms = 0;
        int64_t last_request_ms = -1000000;  // 首次立刻探一次状态
        for (;;) {
            robot_state_t state;
            uint32_t seq = 0;
            const int64_t now_ms = esp_timer_get_time() / 1000;
            const bool valid = robot_get_state_seq(&state, &seq);
            if (valid) {
                // 只在新状态帧到来时喂给联动状态机：状态帧停发时不拿旧角度累计时间，
                // 免得把上一次的抬手/转头误判成新动作。
                if (seq != last_seq) {
                    last_seq = seq;
                    last_rx_ms = now_ms;
                    const servo_linkage::Input input = MakeLinkageInput(state);
                    {
                        std::lock_guard<std::mutex> lock(linkage_mutex_);
                        const servo_linkage::Output out =
                            posture_linkage_.Update(input, static_cast<uint64_t>(now_ms));
                        if (linkage_enabled_) {
                            ApplyLinkageOutput(out);
                        }
                    }
                }
                if (now_ms - last_rx_ms >= kRobotLinkagePollMs &&
                    now_ms - last_request_ms >= kRobotLinkagePollMs) {
                    robot_request_status();
                    last_request_ms = now_ms;
                }
            } else if (now_ms - last_request_ms >= kRobotLinkageIdlePollMs) {
                robot_request_status();
                last_request_ms = now_ms;
            }
            // 待机小动作（v0.8）：只在设备待命时按空闲时长与时段产生微表情，经主任务
            // 再次确认待命/播放空闲后交给显示层；不响提示音、不抢占高优先级通道。
            {
                int hour = 0;
                const bool wall_valid = IdleWallClock(&hour);
                const bool idle_allowed =
                    Application::GetInstance().GetDeviceState() == kDeviceStateIdle &&
                    display_ != nullptr && display_->CanShowIdleExpression();
                const idle_actions::Action action = idle_scheduler_.Tick(
                    static_cast<uint64_t>(now_ms), idle_allowed, wall_valid, hour);
                if (action.expression != nullptr && display_ != nullptr) {
                    const std::string expression = action.expression;
                    const int duration = action.duration_ms;
                    Application::GetInstance().Schedule([this, expression, duration]() {
                        auto& app = Application::GetInstance();
                        if (app.GetDeviceState() != kDeviceStateIdle) {
                            return;
                        }
                        if (!app.GetAudioService().IsPlaybackIdle()) {
                            return;
                        }
                        if (display_ != nullptr &&
                            display_->SetIdleExpression(expression, duration)) {
                            ESP_LOGI(TAG, "idle action=%s duration=%d", expression.c_str(),
                                     duration);
                        }
                    });
                }
            }
            vTaskDelay(pdMS_TO_TICKS(kRobotLinkageLoopMs));
        }
    }

    static void LinkageTaskEntry(void* arg) {
        static_cast<YiHezai*>(arg)->PostureLinkageLoop();
    }

    void StartPostureLinkage() {
        // 优先级 2、钉核 0：低于 UART RX(5)/WiFi(3) 和语音/显示链路，只做轻量计算。
        xTaskCreatePinnedToCore(LinkageTaskEntry, "robot_linkage", 4096, this, 2, nullptr, 0);
    }

    void InitializeTools() {
        auto& mcp_server = McpServer::GetInstance();
        // 基础动作控制
        mcp_server.AddTool(
            "self.robot.basic_control",
            "控制机器人持续执行基础动作。机器人支持以下动作：\n"
            "forward: 向前移动\nbackward: 向后移动\nturn_left: 向左转\nturn_right: 向右转\nstop: "
            "立即停止当前动作",
            PropertyList({
                Property("action", kPropertyTypeString),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                const std::string& action = properties["action"].value<std::string>();
                // 将字符串动作映射为动作码,封装成自定义帧通过 UART 发送
                bool ok = robot_send_command(action.c_str());
                ESP_LOGI(TAG, "action = %s, send %s", action.c_str(), ok ? "ok" : "failed");
                if (ok) {
                    // 眼神跟随：转向时看向要转的那一侧，停止或前进后退时回正
                    const int gaze = action == "turn_left"   ? eye_expression::kGazeLeft
                                     : action == "turn_right" ? eye_expression::kGazeRight
                                                              : eye_expression::kGazeNone;
                    display_->SetMotionGaze(gaze);
                    return "机器人已执行动作：" + action;
                } else {
                    return "无法识别的动作：" + action +
                           ",请从 forward/backward/turn_left/turn_right/stop 中选择";
                }
            });

        mcp_server.AddTool(
            "self.robot.get_message",
            "获取机器人舵机板的状态信息("
            "运行状态、错误码、电源电压、板温、各舵机角度、左右轮转速、剩余电量)。\n"
            "根据用户询问的内容,用英文逗号分隔选择要返回的字段(可组合),取值如下：\n"
            "status: 运行状态(空闲/运行中/异常/急停)\n"
            "error: 错误码(仅在状态为异常时返回原因,正常时忽略)\n"
            "voltage: 电源电压\n"
            "temperature: 板温\n"
            "servo: 各舵机角度(左手臂、右手臂、脖子俯仰、脖子转动)\n"
            "speed: 左右轮转速\n"
            "battery: 剩余电量\n"
            "传 'all' 或不传表示返回全部字段。例如：用户问\"电压和电量\"时传 'voltage,battery'；"
            "用户问\"舵机角度\"时传 'servo'。",
            PropertyList({
                Property("fields", kPropertyTypeString, std::string("all")),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                // 解析用户询问的字段,只播报请求的数据
                std::string fields = "all";
                try {
                    fields = properties["fields"].value<std::string>();
                } catch (const std::exception&) {
                    fields = "all";
                }
                // 转小写,大小写不敏感
                for (auto& c : fields) {
                    c = (char)tolower((unsigned char)c);
                }
                uint32_t mask = 0;
                if (fields == "all" || fields.empty()) {
                    mask = ROBOT_FIELD_ALL;
                } else {
                    if (fields.find("status") != std::string::npos)
                        mask |= ROBOT_FIELD_STATUS;
                    if (fields.find("error") != std::string::npos)
                        mask |= ROBOT_FIELD_ERROR;
                    if (fields.find("voltage") != std::string::npos)
                        mask |= ROBOT_FIELD_VOLTAGE;
                    if (fields.find("temperature") != std::string::npos)
                        mask |= ROBOT_FIELD_TEMPERATURE;
                    if (fields.find("servo") != std::string::npos)
                        mask |= ROBOT_FIELD_SERVO;
                    if (fields.find("speed") != std::string::npos)
                        mask |= ROBOT_FIELD_SPEED;
                    if (fields.find("battery") != std::string::npos)
                        mask |= ROBOT_FIELD_BATTERY;
                }

                char buffer[256];  // 分配固定大小缓冲区
                // 查询最新状态(单槽缓存,只保留最新一帧)并按掩码选择性格式化
                robot_recv_mesg_ex(buffer, sizeof(buffer), mask);
                ESP_LOGI(TAG, "recv msg = %s", buffer);
                // 返回的中文自然语言会作为工具结果发送给大模型,
                // 小智最终以语音形式向用户播报该状态信息
                return std::string(buffer);
            });

        // 只读姿态联动：只读取状态帧（不控制舵机），把脖子转动、手臂动作、故障/低电
        // 转成眼神、短时表情和提示音。查询/校准/开关工具都只操作联动状态。
        mcp_server.AddTool(
            "self.robot.get_pose",
            "获取机器人当前姿态与只读姿态联动状态：脖子转动/俯仰、左右手臂相对基线的角度"
            "（同时给出状态帧里的原始角度，便于核对舵机板是否上报）、是否抬起、当前联动眼神、"
            "最近一次联动事件、联动是否开启。"
            "只读取舵机板状态帧，不控制任何舵机。用户问\"脖子转了多少度\"、\"手抬起来了吗\"、"
            "\"姿态联动开着吗\"时调用。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                robot_state_t state;
                const bool has_state = robot_get_state(&state);
                servo_linkage::Status link_status;
                bool enabled = false;
                {
                    std::lock_guard<std::mutex> lock(linkage_mutex_);
                    link_status = posture_linkage_.GetStatus();
                    enabled = linkage_enabled_;
                }
                std::string text = std::string("姿态联动：") + (enabled ? "已开启。" : "已关闭。");
                if (!has_state || !link_status.initialized) {
                    text += "还没有收到舵机板状态。";
                    return text;
                }
                char part[256];
                if (link_status.have_neck_yaw) {
                    const float pitch =
                        link_status.have_neck_pitch ? link_status.neck_pitch_delta_d0 / 10.0f
                                                    : 0.0f;
                    if (state.has_servo[3]) {
                        std::snprintf(part, sizeof(part),
                                      "脖子转动相对基线 %+.1f 度（状态帧原始 %.1f 度），"
                                      "俯仰 %+.1f 度，当前眼神：%s。",
                                      link_status.neck_yaw_delta_d0 / 10.0f,
                                      state.servo_angle[3] / 10.0f, pitch,
                                      LinkageGazeChinese(link_status.gaze));
                    } else {
                        std::snprintf(part, sizeof(part),
                                      "脖子转动相对基线 %+.1f 度（当前状态帧未带该字段），"
                                      "俯仰 %+.1f 度，当前眼神：%s。",
                                      link_status.neck_yaw_delta_d0 / 10.0f, pitch,
                                      LinkageGazeChinese(link_status.gaze));
                    }
                } else {
                    std::snprintf(part, sizeof(part), "脖子角度：未收到。");
                }
                text += part;
                for (int i = 0; i < 2; i++) {
                    const char* name = i == 0 ? "左手臂" : "右手臂";
                    const char* raised = link_status.arm_raised[i] ? "抬起" : "放下";
                    if (!link_status.have_arm[i]) {
                        std::snprintf(part, sizeof(part), "%s：未收到角度。", name);
                    } else if (state.has_servo[i]) {
                        std::snprintf(part, sizeof(part),
                                      "%s相对基线 %+.1f 度（状态帧原始 %.1f 度，%s）。", name,
                                      link_status.arm_delta_d0[i] / 10.0f,
                                      state.servo_angle[i] / 10.0f, raised);
                    } else {
                        std::snprintf(part, sizeof(part),
                                      "%s相对基线 %+.1f 度（当前状态帧未带该字段，%s）。", name,
                                      link_status.arm_delta_d0[i] / 10.0f, raised);
                    }
                    text += part;
                }
                std::snprintf(part, sizeof(part), "最近联动事件：%s。",
                              LinkageEventChinese(link_status.last_event));
                text += part;
                if (state.has_battery) {
                    const char* level = "正常";
                    if (link_status.battery_level == servo_linkage::BatteryLevel::kLow) {
                        level = "低电提醒";
                    } else if (link_status.battery_level == servo_linkage::BatteryLevel::kWarn) {
                        level = "偏低提醒";
                    }
                    std::snprintf(part, sizeof(part), "剩余电量 %d%%，电量提醒：%s。",
                                  static_cast<int>(state.battery_percent), level);
                    text += part;
                }
                return text;
            });

        mcp_server.AddTool(
            "self.robot.calibrate_pose",
            "把机器人当前姿态记为只读姿态联动的基线（脖子居中、手臂自然放下的位置）。"
            "用户说\"校准姿态\"、\"把现在的位置设为基准\"，或姿态联动方向/抬手判断不准时调用；"
            "调用前提醒用户先把脖子摆正、手臂放下。只读取状态帧，不控制任何舵机。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                robot_state_t state;
                if (!robot_get_state(&state)) {
                    return std::string("还没有收到舵机板状态，无法校准。");
                }
                const servo_linkage::Input input = MakeLinkageInput(state);
                const uint64_t now_ms =
                    static_cast<uint64_t>(esp_timer_get_time() / 1000);
                {
                    std::lock_guard<std::mutex> lock(linkage_mutex_);
                    if (!posture_linkage_.Calibrate(input, now_ms)) {
                        return std::string("姿态校准失败：状态帧无效。");
                    }
                    if (display_ != nullptr) {
                        display_->SetPostureGaze(servo_linkage::kGazeNone);
                        display_->ClearLinkageReaction();
                    }
                }
                return std::string("已把当前姿态记为基线。之后脖子转动会带动眼神，"
                                   "手臂举起/挥手/双臂举起会触发眼睛表情和提示音；"
                                   "如果方向相反，请检查脖子转动方向或联系开发者调整。");
            });

        mcp_server.AddTool(
            "self.robot.set_pose_linkage",
            "打开或关闭只读姿态联动。联动只读取舵机板状态帧来驱动眼神、短时表情和提示音，"
            "不控制任何舵机。enabled=true 打开，enabled=false 关闭（关闭时清掉当前联动的"
            "眼神和表情）。用户说\"关闭姿态联动\"/\"打开姿态联动\"时调用。",
            PropertyList({
                Property("enabled", kPropertyTypeBoolean),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                const bool enabled = properties["enabled"].value<bool>();
                {
                    std::lock_guard<std::mutex> lock(linkage_mutex_);
                    const bool changed = linkage_enabled_ != enabled;
                    linkage_enabled_ = enabled;
                    if (display_ != nullptr) {
                        if (!enabled) {
                            display_->SetPostureGaze(servo_linkage::kGazeNone);
                            display_->ClearLinkageReaction();
                        } else if (changed) {
                            display_->SetPostureGaze(posture_linkage_.GetStatus().gaze);
                        }
                    }
                }
                return std::string(enabled ? "姿态联动已开启。" : "姿态联动已关闭。");
            });

        // 切换角色：正常角色（默认，保留 10 种情绪）与写轮眼角色（三勾玉打底，
        // 表情更激进，另可点瞳术表情）。角色只保存在内存里，每次被叫醒复位为正常角色。
        mcp_server.AddTool(
            "self.eyes.set_character",
            "切换机器人的眼睛角色。用户说\"打开写轮眼\"/\"切到写轮眼\"/\"打开写轮眼模式\"时传 sharingan；"
            "说\"切回正常\"/\"关闭写轮眼\"/\"恢复普通眼睛\"时传 normal。重新叫醒会复位为 normal。\n"
            "normal：正常角色（默认），只显示 10 种普通情绪表情。\n"
            "sharingan：写轮眼角色，默认三勾玉写轮眼，表情偏激进；切到该角色后可用 "
            "self.eyes.set_expression 点 mangekyo（万花筒写轮眼）、eternal_mangekyo（永恒万花筒写轮眼）、"
            "rinnegan（轮回眼，静止单帧）。",
            PropertyList({
                Property("character", kPropertyTypeString),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                std::string character = properties["character"].value<std::string>();
                for (auto& c : character) {  // 转小写,大小写不敏感
                    c = (char)tolower((unsigned char)c);
                }
                if (!display_->SetCharacter(character)) {
                    return "不支持的角色：" + character +
                           "。可用角色：normal（正常角色）、sharingan（写轮眼角色）";
                }
                return "眼睛已切换为 " + character + " 角色";
            });

        // 按名字点表情。表情名与 tools/gen_eyes.py 的保留情绪表、assets/emotions/<名字>_right.rle
        // 一致，改表情表时同步修改 kExpressionHelp。
        mcp_server.AddTool(
            "self.eyes.set_expression",
            std::string("让机器人的眼睛显示指定表情。用户点名要某种表情、情绪或眼神时调用，例如\"做一个眨眼的表情\"、"
                        "\"扮个酷\"、\"比个心\"。expression 取值：\n") +
                kExpressionHelp +
                "\nnormal（正常角色）只用以上 10 种情绪（旧名 laughing/funny/silly/delicious、crying、"
                "shocked、kissy、confident、confused、embarrassed、relaxed 仍接受，映射到保留的表情）；"
                "sharingan（写轮眼角色）下这些情绪会显示写轮眼风格（happy 组显示写轮眼冷笑、angry/furious "
                "显示写轮眼生气，其余回退三勾玉），另可点：furious 暴怒（同生气，写轮眼激进表情）、"
                "mangekyo 万花筒写轮眼、eternal_mangekyo 永恒万花筒写轮眼、rinnegan 轮回眼（静止单帧）。"
                "要显示写轮眼或瞳术表情，先用 self.eyes.set_character 切到 sharingan。"
                "\n表情保持 duration_ms 毫秒后自动恢复为当前角色的默认表情。",
            PropertyList({
                Property("expression", kPropertyTypeString),
                Property("duration_ms", kPropertyTypeInteger, 5000, 500, 60000),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                // 必填项缺失、数值超出范围的情况由 MCP 层校验并直接报错，到这里参数一定合法
                std::string expression = properties["expression"].value<std::string>();
                const int duration_ms = properties["duration_ms"].value<int>();
                // 转小写,大小写不敏感(表情名都是小写)
                for (auto& c : expression) {
                    c = (char)tolower((unsigned char)c);
                }
                if (!display_->SetExpressionOverride(expression, duration_ms)) {
                    return "不支持的表情：" + expression + "。可用表情：" + kExpressionHelp +
                           "；写轮眼角色另可用 furious、mangekyo、eternal_mangekyo、rinnegan";
                }
                return "眼睛已切换为表情 " + expression + "，保持 " + std::to_string(duration_ms) + " 毫秒";
            });

        // 预置眼睛表情序列/写轮眼进化与瞳术口令演出（v0.8，A1+A7）：只接受预置场景名，
        // 不开放任意脚本；复用现有 28 个素材与角色映射，写轮眼/瞳术场景播完恢复原角色。
        mcp_server.AddTool(
            "self.eyes.play_sequence",
            "播放一段预置的眼睛表情序列演出（不新增素材，约 2–4 秒）。用户说"
            "\"进化写轮眼\"\"开写轮眼\"\"写轮眼进化\"\"生气开眼\"、\"月读\"、\"天照\"、\"须佐能乎\"、"
            "\"情绪过山车\"、\"欢迎\"、\"晚安\"等口令时调用。scene 取值：\n"
            "sharingan_evolution 写轮眼进化（写轮眼生气→三勾玉→万花筒→永恒万花筒→轮回眼）\n"
            "tsukuyomi 月读（万花筒→三勾玉→万花筒→永恒万花筒→轮回眼）\n"
            "amaterasu 天照（写轮眼生气→万花筒→永恒万花筒→轮回眼）\n"
            "susanoo 须佐能乎（永恒万花筒→轮回眼→永恒万花筒→写轮眼生气）\n"
            "rollercoaster 情绪过山车（开心→生气→难过→惊讶→喜欢）\n"
            "welcome 欢迎（开心→眨眼→喜欢）\n"
            "goodnight 晚安（困→眨眼→困）\n"
            "写轮眼与瞳术场景演出期间会临时切到写轮眼角色，演完恢复原角色；其余场景按当前角色"
            "映射。被叫醒、切换角色、点名新表情或播放新场景会中断演出。提示音只在待命且播放"
            "空闲时响。",
            PropertyList({
                Property("scene", kPropertyTypeString),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                std::string scene = properties["scene"].value<std::string>();
                for (auto& c : scene) {  // 转小写,大小写不敏感
                    c = (char)tolower((unsigned char)c);
                }
                if (!display_->PlaySequence(scene)) {
                    return "不支持的演出场景：" + scene +
                           "。可用场景：sharingan_evolution（写轮眼进化）、tsukuyomi（月读）、"
                           "amaterasu（天照）、susanoo（须佐能乎）、rollercoaster（情绪过山车）、"
                           "welcome（欢迎）、goodnight（晚安）";
                }
                eye_sequence::Scene parsed = eye_sequence::Scene::kNone;
                if (eye_sequence::ParseScene(scene, &parsed)) {
                    const std::string_view sound = SceneSoundAsset(parsed);
                    if (!sound.empty()) {
                        const std::string_view captured = sound;
                        Application::GetInstance().Schedule([captured]() {
                            auto& app = Application::GetInstance();
                            if (app.GetDeviceState() != kDeviceStateIdle) {
                                return;
                            }
                            if (!app.GetAudioService().IsPlaybackIdle()) {
                                return;
                            }
                            app.PlaySound(captured);
                        });
                    }
                }
                return "开始播放眼睛演出：" + scene;
            });

        // 眼睛屏黑屏自愈：进入待命一段时间后单眼可能被杂散 DISPOFF/SLPIN 或电源
        // 毛刺复位关黑（详见 InitializeDisplay 里 keep-alive 注释）。此工具重发面板
        // 初始化序列并整屏重绘，无需重启设备即可恢复，也用于现场验证根因。
        mcp_server.AddTool(
            "self.display.revive",
            "重新初始化眼睛显示屏。当某一只眼睛（或双眼）显示变黑但语音交互仍正常时调用"
            "（无需重启设备），可将屏幕从异常关断状态恢复。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                ESP_LOGW(TAG, "display revive requested via MCP");
                display_->RevivePanel();
                if (secondary_display_ != nullptr) {
                    secondary_display_->RevivePanel();
                }
                return "双眼屏幕已重新初始化";
            });
    }

public:
    // 构造函数
    YiHezai() : boot_button_(BOOT_BUTTON_GPIO) {
        LogResetReason();
        // display-only 测试模式只保留显示链路（SPI + 双屏 + LVGL + 背光 + 健康监测）。
        // GetAudioCodec() 为惰性静态构造，此模式下无人调用，codec/I2C 均不会触碰
#if !CONFIG_DISPLAY_ONLY_TEST
        InitializeI2c();
#endif
        InitializeSpi();
        InitializeDisplay();
#if !CONFIG_DISPLAY_ONLY_TEST
        InitializeButtons();
        InitializeTools();
        // UART 最后初始化：其后台 RX 任务(优先级 5、钉核 0)若在启动早期就绪，
        // 会抢占干扰 I2C/SPI/LVGL 等组件初始化，故放在其他组件完成之后。
        uart_init();
        // 只读姿态联动任务依赖 UART 状态缓存，放在 UART 之后；不发送舵机控制命令。
        StartPostureLinkage();
#endif
        // 恢复背光亮度（PwmBacklight 初始 duty=0，必须调用才能点亮屏幕）
        if (GetBacklight()) {
            GetBacklight()->RestoreBrightness();
        }
        StartHealthMonitor();
    }

private:
    // ---- 崩溃取证：复位原因 + 周期健康日志 ----
    // "偶发死机"根因未定位，先保证每次异常都留下证据：
    // 1) 开机解码 esp_reset_reason()，区分 看门狗/panic/欠压/上电；
    // 2) 30s 一条堆趋势日志，min（历史最低水位）持续下探 = 泄漏，
    //    配合 ESP_TASK_WDT_PANIC 的自愈重启，事后可从串口日志还原现场。
    static void LogResetReason() {
        const char* reason;
        switch (esp_reset_reason()) {
            case ESP_RST_POWERON:   reason = "POWERON 上电"; break;
            case ESP_RST_SW:        reason = "SW 软件重启/OTA"; break;
            case ESP_RST_PANIC:     reason = "PANIC 异常崩溃"; break;
            case ESP_RST_INT_WDT:   reason = "INT_WDT 中断看门狗"; break;
            case ESP_RST_TASK_WDT:  reason = "TASK_WDT 任务饿死"; break;
            case ESP_RST_WDT:       reason = "WDT 其他看门狗"; break;
            case ESP_RST_BROWNOUT:  reason = "BROWNOUT 欠压"; break;
            case ESP_RST_DEEPSLEEP: reason = "DEEPSLEEP"; break;
            default:                reason = "其他"; break;
        }
        ESP_LOGI(TAG, "reset reason: %s", reason);
    }

    void StartHealthMonitor() {
        const esp_timer_create_args_t args = {
            .callback = [](void*) {
                // free=当前内部堆余量 min=历史最低(单调，持续下探即泄漏)
                // psram=外部堆余量 largest=内部最大连续块(碎片化/大分配失败指标)
                ESP_LOGI(TAG, "health: heap=%u min=%u psram=%u largest_int=%u",
                         static_cast<unsigned>(esp_get_free_heap_size()),
                         static_cast<unsigned>(esp_get_minimum_free_heap_size()),
                         static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                         static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
            },
            .name = "health_mon",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&args, &health_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(health_timer_, 30 * 1000000ULL));
    }

    esp_timer_handle_t health_timer_ = nullptr;

    // 获取音频编解码器
    virtual AudioCodec* GetAudioCodec() override {
        static BoxAudioCodec audio_codec(
            codec_i2c_bus_, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR, AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE, AUDIO_INPUT_GAIN, -1, 0.0f, AUDIO_INPUT_DUAL_MIC);
        return &audio_codec;
    }

    // 获取显示屏
    virtual Display* GetDisplay() override { return display_; }

    // 获取背光控制
    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
};

// 注册开发板
DECLARE_BOARD(YiHezai);
