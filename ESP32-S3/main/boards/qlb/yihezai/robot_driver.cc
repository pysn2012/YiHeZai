#include "robot_driver.h"

#include "esp_log.h"
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <string>
#include "freertos/queue.h"
#include "wifi_manager.h"
#include "ssid_manager.h"

static const char* TAG = "UART_CORE";
static QueueHandle_t s_uart_queue = NULL;  /* UART 驱动事件队列,仅本文件使用 */

/* ================================================================
 * 帧协议实现
 *   帧: AA 55 | type(1B) | len(1B) | payload(len B) | sum(1B)
 *   sum = (type + len + 所有 payload 字节) 累加和的低 8 位
 * 详见 robot_driver.h 顶部协议注释。
 * ================================================================ */

/* ---- 接收侧: 逐字节帧解析状态机 ---- */
typedef enum {
    FRAME_STATE_IDLE,     /* 等待帧头1 */
    FRAME_STATE_HEAD1,    /* 已收帧头1,等待帧头2 */
    FRAME_STATE_TYPE,     /* 已收帧头2,等待类型 */
    FRAME_STATE_LEN,      /* 已收类型,等待长度 */
    FRAME_STATE_PAYLOAD,  /* 收集 payload */
    FRAME_STATE_SUM,      /* 已收 payload,等待校验 */
} frame_state_t;

static frame_state_t s_rx_state = FRAME_STATE_IDLE;
static uint8_t s_rx_type = 0;
static uint8_t s_rx_len = 0;
static uint8_t s_rx_sum = 0;
static uint8_t s_rx_index = 0;
static uint8_t s_rx_payload[ROBOT_FRAME_MAX_PAYLOAD];

/* ---- 最新状态缓存(后台接收任务维护,互斥锁保护) ---- */
static SemaphoreHandle_t s_state_mutex = NULL;
static robot_state_t s_latest_state;
static uint32_t s_state_seq = 0;   /* 状态更新序号,用于等待新状态(锁内读写) */

/* ---- WiFi 信息同步: 缓存上次通过 UART 发送的 SSID/密码,仅变化时重发 ---- */
static std::string s_last_wifi_ssid;
static std::string s_last_wifi_password;

static void robot_frame_handle(uint8_t type, const uint8_t* payload, uint8_t len);
static void robot_send_frame(uint8_t type, const uint8_t* payload, uint8_t len);

/* 复位帧解析状态机 */
static void robot_frame_reset(void) {
    s_rx_state = FRAME_STATE_IDLE;
    s_rx_index = 0;
    s_rx_sum = 0;
}

/* 向解析状态机喂入收到的字节 */
static void robot_frame_feed(const uint8_t* data, int len) {
    for (int i = 0; i < len; i++) {
        uint8_t b = data[i];
        switch (s_rx_state) {
        case FRAME_STATE_IDLE:
            if (b == ROBOT_FRAME_HEAD1) {
                s_rx_state = FRAME_STATE_HEAD1;
            }
            break;
        case FRAME_STATE_HEAD1:
            if (b == ROBOT_FRAME_HEAD2) {
                s_rx_state = FRAME_STATE_TYPE;
                s_rx_sum = 0;
            } else if (b == ROBOT_FRAME_HEAD1) {
                /* 连续 0xAA 0xAA ...,保持等待帧头2,继续同步 */
            } else {
                s_rx_state = FRAME_STATE_IDLE;
            }
            break;
        case FRAME_STATE_TYPE:
            s_rx_type = b;
            s_rx_sum += b;
            s_rx_state = FRAME_STATE_LEN;
            break;
        case FRAME_STATE_LEN:
            s_rx_len = b;
            s_rx_sum += b;
            s_rx_index = 0;
            if (s_rx_len > ROBOT_FRAME_MAX_PAYLOAD) {
                /* 非法长度,整帧丢弃,重新同步 */
                ESP_LOGW(TAG, "Invalid frame length %d, resync", s_rx_len);
                robot_frame_reset();
            } else if (s_rx_len == 0) {
                s_rx_state = FRAME_STATE_SUM;
            } else {
                s_rx_state = FRAME_STATE_PAYLOAD;
            }
            break;
        case FRAME_STATE_PAYLOAD:
            s_rx_payload[s_rx_index++] = b;
            s_rx_sum += b;
            if (s_rx_index >= s_rx_len) {
                s_rx_state = FRAME_STATE_SUM;
            }
            break;
        case FRAME_STATE_SUM:
            if (b == (uint8_t)s_rx_sum) {
                robot_frame_handle(s_rx_type, s_rx_payload, s_rx_len);
            } else {
                ESP_LOGW(TAG, "Frame checksum error (type=0x%02X len=%d)", s_rx_type, s_rx_len);
            }
            robot_frame_reset();
            break;
        default:
            robot_frame_reset();
            break;
        }
    }
}

/* 处理一帧完整数据 */
static void robot_frame_handle(uint8_t type, const uint8_t* payload, uint8_t len) {
    if (type == ROBOT_FRAME_STATE) {
        /* 解析状态帧 payload(字段按序,允许省略尾部) */
        robot_state_t st;
        memset(&st, 0, sizeof(st));
        st.valid = true;

        int idx = 0;
        if (idx < len) st.status = payload[idx++];
        if (idx < len) st.error_code = payload[idx++];
        if (idx + 2 <= len) {
            st.has_voltage = true;
            /* payload 单位 0.1V(如 74 -> 7.4V),换算为 mV 存储 */
            st.voltage_mv = (uint16_t)(((payload[idx] << 8) | payload[idx + 1]) * 100u);
            idx += 2;
        }
        if (idx < len) {
            st.has_temperature = true;
            st.temperature = (int8_t)payload[idx++]; /* 1℃ */
        }
        for (int s = 0; s < 4; s++) {
            if (idx + 2 <= len) {
                uint16_t angle = (uint16_t)((payload[idx] << 8) | payload[idx + 1]); /* 大端, 0.1° */
                idx += 2;
                if (angle != ROBOT_SERVO_NOT_CONNECTED) {
                    st.has_servo[s] = true;
                    st.servo_angle[s] = angle;
                }
            }
        }
        for (int w = 0; w < 2; w++) {
            if (idx + 2 <= len) {
                int16_t speed = (int16_t)((payload[idx] << 8) | payload[idx + 1]); /* 大端, rpm, 负=反转 */
                idx += 2;
                st.has_wheel_speed[w] = true;
                st.wheel_speed[w] = speed;
            }
        }
        if (idx < len) {
            st.has_battery = true;
            st.battery_percent = payload[idx++];
        }

        /* 单槽缓存: 新帧直接覆盖旧帧,只保留最新一帧状态 */
        if (xSemaphoreTake(s_state_mutex, portMAX_DELAY)) {
            s_latest_state = st;
            s_state_seq++;
            xSemaphoreGive(s_state_mutex);
        }
        // 舵机原始角度变化时打一条信息级日志，便于现场核对状态帧里四路舵机字段
        // （例如手臂原始角度是否一直为 0）。只在首次收帧、帧长变化或某路角度/连接状态
        // 变化时输出，不随周期状态帧刷屏。
        {
            static bool logged = false;
            static uint8_t logged_len = 0;
            static bool logged_has[4] = {false, false, false, false};
            static uint16_t logged_angle[4] = {0, 0, 0, 0};
            bool changed = !logged || len != logged_len;
            for (int s = 0; s < 4 && !changed; s++) {
                if (st.has_servo[s] != logged_has[s] ||
                    st.servo_angle[s] != logged_angle[s]) {
                    changed = true;
                }
            }
            if (changed) {
                ESP_LOGI(TAG,
                         "State frame len=%d servo raw(0.1deg): L=%d R=%d pitch=%d yaw=%d "
                         "(-1=未接/未带)",
                         (int)len,
                         st.has_servo[0] ? (int)st.servo_angle[0] : -1,
                         st.has_servo[1] ? (int)st.servo_angle[1] : -1,
                         st.has_servo[2] ? (int)st.servo_angle[2] : -1,
                         st.has_servo[3] ? (int)st.servo_angle[3] : -1);
                logged = true;
                logged_len = len;
                for (int s = 0; s < 4; s++) {
                    logged_has[s] = st.has_servo[s];
                    logged_angle[s] = st.servo_angle[s];
                }
            }
        }
        /* 周期上报帧走调试级：信息级每帧打日志会在 UART 上阻塞放大抢占时长 */
        ESP_LOGD(TAG, "State: status=%d err=%d volt=%umV temp=%dC lw=%drpm rw=%drpm bat=%d%%",
                 st.status, st.error_code, st.voltage_mv,
                 (int)st.temperature, (int)st.wheel_speed[0], (int)st.wheel_speed[1],
                 (int)st.battery_percent);
    } else {
        ESP_LOGI(TAG, "Recv frame type=0x%02X len=%d (ignored)", type, len);
    }
}

/* ---- 发送侧: 组帧并写入 UART ---- */
static void robot_send_frame(uint8_t type, const uint8_t* payload, uint8_t len) {
    uint8_t frame[ROBOT_FRAME_MAX_PAYLOAD + 5]; /* 帧头2 + 类型 + 长度 + payload + 校验 */
    frame[0] = ROBOT_FRAME_HEAD1;
    frame[1] = ROBOT_FRAME_HEAD2;
    frame[2] = type;
    frame[3] = len;
    uint8_t sum = type + len;
    for (int i = 0; i < len; i++) {
        frame[4 + i] = payload[i];
        sum += payload[i];
    }
    frame[4 + len] = sum;
    uart_write_bytes(GPIO_UART_NUM, frame, 4 + len + 1);
    ESP_LOGD(TAG, "TX frame type=0x%02X len=%d", type, len);  /* 调试级:MCP 工具层已有结果日志 */
}

/* ---- 字符串动作 -> 动作码映射 ---- */
typedef struct {
    const char* name; /* 动作字符串(与 MCP 工具描述一致) */
    uint8_t     cmd;  /* 动作码 */
} robot_cmd_map_t;

static const robot_cmd_map_t kCmdMap[] = {
    { "forward",    ROBOT_CMD_FORWARD    },
    { "backward",   ROBOT_CMD_BACKWARD   },
    { "turn_left",  ROBOT_CMD_TURN_LEFT  },
    { "turn_right", ROBOT_CMD_TURN_RIGHT },
    { "stop",       ROBOT_CMD_STOP       },
    { "get_status", ROBOT_CMD_GET_STATUS },
};

static bool robot_cmd_from_string(const char* data, uint8_t* cmd) {
    for (size_t i = 0; i < sizeof(kCmdMap) / sizeof(kCmdMap[0]); i++) {
        if (strcmp(data, kCmdMap[i].name) == 0) {
            *cmd = kCmdMap[i].cmd;
            return true;
        }
    }
    return false;
}

/* ---- 后台接收任务 ---- */
static void robot_rx_task(void* arg) {
    uart_event_t event;
    uint8_t buf[64];
    for (;;) {
        if (xQueueReceive(s_uart_queue, &event, portMAX_DELAY)) {
            switch (event.type) {
            case UART_DATA:
                /* 把缓冲中的数据全部读出并喂给帧解析状态机 */
                for (;;) {
                    size_t len = 0;
                    uart_get_buffered_data_len(GPIO_UART_NUM, &len);
                    if (len == 0) break;
                    int n = uart_read_bytes(GPIO_UART_NUM, buf,
                                            len > sizeof(buf) ? sizeof(buf) : (int)len,
                                            20 / portTICK_PERIOD_MS);
                    if (n <= 0) break;
                    robot_frame_feed(buf, n);
                }
                break;
            case UART_FIFO_OVF:
            case UART_BUFFER_FULL:
                /* 接收缓冲溢出,清空并重新同步 */
                uart_flush_input(GPIO_UART_NUM);
                robot_frame_reset();
                break;
            case UART_PARITY_ERR:
            case UART_FRAME_ERR:
                uart_flush_input(GPIO_UART_NUM);
                break;
            default:
                break;
            }
        }
    }
}

/* ---- WiFi 信息同步: 获取当前连接凭据,与缓存比较,变化时通过 UART 发送 ---- */

/* 组 WiFi 信息帧并写入 UART。
 * payload 布局: ssid_len(1B) + ssid + pwd_len(1B) + password
 * SSID 截断到 32 字节,密码截断到 64 字节(协议上限)。 */
static void robot_send_wifi_frame(const std::string& ssid, const std::string& password) {
    uint8_t payload[1 + 32 + 1 + 64];
    int idx = 0;
    uint8_t ssid_len = (uint8_t)(ssid.size() > 32 ? 32 : ssid.size());
    uint8_t pwd_len  = (uint8_t)(password.size() > 64 ? 64 : password.size());

    payload[idx++] = ssid_len;
    memcpy(&payload[idx], ssid.data(), ssid_len);
    idx += ssid_len;
    payload[idx++] = pwd_len;
    memcpy(&payload[idx], password.data(), pwd_len);
    idx += pwd_len;

    uint8_t frame[sizeof(payload) + 5];
    frame[0] = ROBOT_FRAME_HEAD1;
    frame[1] = ROBOT_FRAME_HEAD2;
    frame[2] = ROBOT_FRAME_WIFI_INFO;
    frame[3] = (uint8_t)idx;
    uint8_t sum = (uint8_t)(ROBOT_FRAME_WIFI_INFO + idx);
    for (int i = 0; i < idx; i++) {
        frame[4 + i] = payload[i];
        sum += payload[i];
    }
    frame[4 + idx] = sum;
    uart_write_bytes(GPIO_UART_NUM, frame, 4 + idx + 1);
    ESP_LOGI(TAG, "TX wifi info: ssid=%s pwd_len=%d", ssid.c_str(), pwd_len);
}

/* 读取当前连接的 WiFi SSID/密码,与缓存不一致则组帧发送并更新缓存。
 * 未连接或凭据未保存时静默返回。 */
static void robot_check_and_send_wifi(void) {
    auto& wifi = WifiManager::GetInstance();
    if (!wifi.IsConnected()) {
        return;
    }

    std::string ssid = wifi.GetSsid();
    std::string password;
    const auto& list = SsidManager::GetInstance().GetSsidList();
    for (const auto& item : list) {
        if (item.ssid == ssid) {
            password = item.password;
            break;
        }
    }

    // if (ssid == s_last_wifi_ssid && password == s_last_wifi_password) {
    //     return;
    // }

    s_last_wifi_ssid = ssid;
    s_last_wifi_password = password;
    robot_send_wifi_frame(ssid, password);
}

/* WiFi 信息同步任务: 短间隔轮询连接状态,检测到"断开->连接"跃迁
 * (配网成功/重连)立即检查发送一次;另按周期兜底捕获运行中凭据变化 */
static void robot_wifi_sync_task(void* arg) {
    bool was_connected = false;
    uint32_t elapsed_ms = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(ROBOT_WIFI_POLL_INTERVAL_MS));
        elapsed_ms += ROBOT_WIFI_POLL_INTERVAL_MS;

        bool connected = WifiManager::GetInstance().IsConnected();
        bool just_connected = connected && !was_connected;
        was_connected = connected;

        if (just_connected || elapsed_ms >= ROBOT_WIFI_SYNC_INTERVAL_MS) {
            robot_check_and_send_wifi();
            elapsed_ms = 0;
        }
    }
}

/* ================================================================
 * 对外 API
 * ================================================================ */

void uart_init(void) {
    uart_config_t uart_config = {
        .baud_rate = 115200,            /* 波特率 */
        .data_bits = UART_DATA_8_BITS,  /* 数据位 */
        .parity = UART_PARITY_DISABLE,  /* 奇偶校验 */
        .stop_bits = UART_STOP_BITS_1,  /* 停止位 */
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, /* 流控 */
        .rx_flow_ctrl_thresh = 122,     /* 硬件RTS阈值 */
    };
    ESP_ERROR_CHECK(uart_param_config(GPIO_UART_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(GPIO_UART_NUM, GPIO_UART_TX, GPIO_UART_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    /* 安装UART驱动(带事件队列,后台任务阻塞等待数据事件) */
    ESP_ERROR_CHECK(uart_driver_install(GPIO_UART_NUM, RX_BUF_SIZE, TX_BUF_SIZE, 10, &s_uart_queue, 0));

    if (s_state_mutex == NULL) {
        s_state_mutex = xSemaphoreCreateMutex();
    }
    memset(&s_latest_state, 0, sizeof(s_latest_state));
    s_state_seq = 0;
    robot_frame_reset();

    /* 优先级 5：低于 audio_input(8)/audio_output(4 同级)，不再抢占语音链路；
     * 钉核 0（WiFi 核），让钉在核 1 的 LVGL 显示任务不被周期性状态帧打断。
     * 115200 轻负载解析，优先级 5 响应余量充足。 */
    xTaskCreatePinnedToCore(robot_rx_task, "robot_uart_rx", 4096, NULL, 5, NULL, 0);

    /* WiFi 信息同步任务: 跃迁即时发送(配网成功/重连) + 周期兜底,
     * 优先级 3、钉核 0,低于 RX 任务,不抢占语音/显示链路 */
    xTaskCreatePinnedToCore(robot_wifi_sync_task, "robot_wifi_sync", 4096, NULL, 3, NULL, 0);

    ESP_LOGI(TAG, "UART core initialized.");
}

/* 将字符串动作映射为动作码,封装成命令帧通过 UART 发送。
 * 成功返回 true;未知动作或空字符串返回 false。 */
bool robot_send_command(const char* data) {
    if (data == NULL || strlen(data) == 0) {
        return false;
    }
    uint8_t cmd = 0;
    if (!robot_cmd_from_string(data, &cmd)) {
        ESP_LOGW(TAG, "Unknown command: %s", data);
        return false;
    }
    uint8_t payload[1] = { cmd };
    robot_send_frame(ROBOT_FRAME_CMD, payload, 1);
    return true;
}

/* 非阻塞读取最新状态缓存 */
bool robot_get_state(robot_state_t* out) {
    if (out == NULL || s_state_mutex == NULL) {
        return false;
    }
    bool ok = false;
    if (xSemaphoreTake(s_state_mutex, portMAX_DELAY)) {
        *out = s_latest_state;
        ok = s_latest_state.valid;
        xSemaphoreGive(s_state_mutex);
    }
    return ok;
}

/* 非阻塞读取最新状态缓存及更新序号：联动任务用序号判断有没有新帧,
 * 避免只看角度时把同一帧重复当成新动作。 */
bool robot_get_state_seq(robot_state_t* out, uint32_t* seq) {
    if (out == NULL || s_state_mutex == NULL) {
        return false;
    }
    bool ok = false;
    if (xSemaphoreTake(s_state_mutex, portMAX_DELAY)) {
        *out = s_latest_state;
        if (seq != NULL) {
            *seq = s_state_seq;
        }
        ok = s_latest_state.valid;
        xSemaphoreGive(s_state_mutex);
    }
    return ok;
}

/* 只发一帧查询命令,不等待应答:供周期轮询的只读联动任务使用,不阻塞调用任务。 */
void robot_request_status(void) {
    uint8_t payload[1] = { ROBOT_CMD_GET_STATUS };
    robot_send_frame(ROBOT_FRAME_CMD, payload, 1);
}

/* 锁内读取状态更新序号 */
static uint32_t robot_state_seq_get(void) {
    uint32_t seq = 0;
    if (s_state_mutex != NULL && xSemaphoreTake(s_state_mutex, portMAX_DELAY)) {
        seq = s_state_seq;
        xSemaphoreGive(s_state_mutex);
    }
    return seq;
}

/* ---- 状态 -> 中文自然语言 ---- */
static const char* kStatusText[] = { "空闲", "运行中", "异常", "急停" };
static const char* kErrorText[]  = { "无错误", "过流", "过温", "通信异常", "堵转", "欠压" };
/* 舵机名称(与协议字段顺序一致: 0左手臂 1右手臂 2脖子俯仰 3脖子转动) */
static const char* kServoNames[] = { "左手臂", "右手臂", "脖子俯仰", "脖子转动" };
static const char* kWheelNames[] = { "左轮", "右轮" };

/* 追加一段文本,自动处理缓冲边界 */
static void append_text(char* data, int max_len, int* pos, const char* fmt, ...) {
    if (max_len <= 0 || *pos >= max_len - 1) return;
    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(data + *pos, max_len - *pos, fmt, args);
    va_end(args);
    if (written < 0) return;
    /* vsnprintf 返回理论长度,截断时钳制到实际可写空间,避免 pos 虚增 */
    if (written > max_len - *pos - 1) written = max_len - *pos - 1;
    *pos += written;
}

/* 把解析后的状态按字段掩码格式化为可供小智播报的中文自然语言。
 * 只播报用户询问的字段(mask 中置位的项),未请求或数据缺失的字段跳过。 */
static void format_state_text(const robot_state_t* st, char* const data, int max_len,
                              uint32_t mask) {
    int pos = 0;

    if (mask & ROBOT_FIELD_STATUS) {
        const char* status_text =
            (st->status <= ROBOT_STATUS_ESTOP) ? kStatusText[st->status] : "未知";
        append_text(data, max_len, &pos, "当前机器人状态：%s。", status_text);
    }
    if ((mask & ROBOT_FIELD_ERROR) && st->status == ROBOT_STATUS_FAULT &&
        st->error_code <= ROBOT_ERR_UNDERVOLT) {
        append_text(data, max_len, &pos, "错误原因：%s。", kErrorText[st->error_code]);
    }
    if ((mask & ROBOT_FIELD_VOLTAGE) && st->has_voltage) {
        append_text(data, max_len, &pos, "电源电压 %.1f 伏。", st->voltage_mv / 1000.0f);
    }
    if ((mask & ROBOT_FIELD_TEMPERATURE) && st->has_temperature) {
        append_text(data, max_len, &pos, "板温 %d 度。", (int)st->temperature);
    }
    if (mask & ROBOT_FIELD_SERVO) {
        for (int s = 0; s < 4; s++) {
            if (st->has_servo[s]) {
                int angle_deg = (st->servo_angle[s] + 5) / 10; /* 0.1° -> 整数度(四舍五入) */
                append_text(data, max_len, &pos, "%s舵机角度 %d 度。", kServoNames[s], angle_deg);
            }
        }
    }
    if (mask & ROBOT_FIELD_SPEED) {
        for (int w = 0; w < 2; w++) {
            if (st->has_wheel_speed[w]) {
                int speed = (int)st->wheel_speed[w];
                if (speed >= 0) {
                    append_text(data, max_len, &pos, "%s转速 %d 转每分钟。", kWheelNames[w], speed);
                } else {
                    append_text(data, max_len, &pos, "%s反转,转速 %d 转每分钟。", kWheelNames[w], -speed);
                }
            }
        }
    }
    if ((mask & ROBOT_FIELD_BATTERY) && st->has_battery) {
        append_text(data, max_len, &pos, "剩余电量 %d%%。", (int)st->battery_percent);
    }

    if (pos == 0) {
        snprintf(data, max_len, "暂无相关状态信息。");
    }
}

/* 查询从机最新状态,并按字段掩码格式化为中文自然语言文本写入 data。
 * 1) 发送查询命令帧;
 * 2) 短等待从机应答(最多 ROBOT_STATUS_WAIT_MS,避免长时间阻塞主线程);
 * 3) 读取最新状态缓存(单槽,仅最新一帧)并按 mask 选择性格式化。
 * 若从机为周期主动上报模式,则缓存始终新鲜,等待通常立即返回。
 * 返回写入 data 的字符数(不含 '\0');全量输出最坏约 200 字节,建议 max_len >= 256。 */
int robot_recv_mesg_ex(char* const data, int max_len, uint32_t fields_mask) {
    if (data == NULL || max_len <= 0) {
        return 0;
    }

    uint32_t before = robot_state_seq_get();

    /* 主动请求一次状态(从机可应答,也可忽略) */
    uint8_t payload[1] = { ROBOT_CMD_GET_STATUS };
    robot_send_frame(ROBOT_FRAME_CMD, payload, 1);

    /* 等待新状态到达 */
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(ROBOT_STATUS_WAIT_MS);
    while (robot_state_seq_get() == before && xTaskGetTickCount() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    robot_state_t st;
    if (!robot_get_state(&st)) {
        snprintf(data, max_len, "暂无状态信息。");
        return (int)strlen(data);
    }
    format_state_text(&st, data, max_len, fields_mask);
    ESP_LOGI(TAG, "Recv formatted: %s", data);
    return (int)strlen(data);
}

int robot_recv_mesg(char* const data, int max_len) {
    return robot_recv_mesg_ex(data, max_len, ROBOT_FIELD_ALL);
}
