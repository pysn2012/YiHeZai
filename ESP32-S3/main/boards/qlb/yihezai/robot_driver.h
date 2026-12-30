#ifndef _ROBOT_DRIVER_H
#define _ROBOT_DRIVER_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "config.h"  /* 串口号/引脚统一取板级定义: GPIO_UART_NUM / GPIO_UART_TX / GPIO_UART_RX */

#ifdef __cplusplus
extern "C" {
#endif

/* 串口发送相关定义 */
#define TX_BUF_SIZE         1024    /* 环形缓冲区大小 */
/* 串口接收相关定义 */
#define RX_BUF_SIZE         1024    /* 环形缓冲区大小 */

/* ================================================================
 * 自定义帧协议(主机 ESP32 <-> 从机舵机板,115200-8N1)
 *
 * 帧格式:
 *   +--------+--------+--------+--------+------------+--------+
 *   | 帧头1  | 帧头2  | 类型   | 长度   | PAYLOAD    | 校验   |
 *   | 0xAA   | 0x55   | 1 B    | 1 B    | len 字节   | 1 B    |
 *   +--------+--------+--------+--------+------------+--------+
 *
 *   - 帧头: 固定 0xAA 0x55,用于字节同步
 *   - 类型: 见 robot_frame_type_t
 *   - 长度: payload 字节数(0 ~ ROBOT_FRAME_MAX_PAYLOAD)
 *   - 校验: 类型 + 长度 + payload 所有字节的累加和,取低 8 位
 *            (不含帧头)
 *
 * 命令帧 (type=0x01, 主机 -> 从机):
 *   payload[0]      = 命令码,见 robot_cmd_t
 *   payload[1..n]   = 参数(预留,当前命令无参数)
 *
 * 状态帧 (type=0x02, 从机 -> 主机,查询应答或主动周期上报):
 *   payload 字段按序排列,允许省略尾部字段(按长度 len 判断),
 *   多字节字段使用大端(网络序),有符号字段用二进制补码:
 *     [0]      status        运行状态: 0=空闲 1=运行中 2=异常 3=急停
 *     [1]      error_code    错误码: 0=无 1=过流 2=过温 3=通信异常
 *                            4=堵转 5=欠压
 *     [2..3]   voltage       电源电压,单位 0.1V,大端(如 74 -> 7.4V)
 *     [4]      temperature   板温,单位 1℃,有符号(int8_t)
 *     [5..6]   servo1        左手臂舵机角度,单位 0.1°,大端,0xFFFF=未接
 *     [7..8]   servo2        右手臂舵机角度,单位 0.1°,大端,0xFFFF=未接
 *     [9..10]  servo3        脖子俯仰舵机角度,单位 0.1°,大端,0xFFFF=未接
 *     [11..12] servo4        脖子转动舵机角度,单位 0.1°,大端,0xFFFF=未接
 *     [13..14] left_wheel    左轮转速,单位 rpm,有符号(int16_t),负=反转
 *     [15..16] right_wheel   右轮转速,单位 rpm,有符号(int16_t),负=反转
 *     [17]     battery       剩余电量百分比 0~100
 *   完整状态帧 payload 共 18 字节;从机至少发送前 2 字节。
 *
 * WiFi信息帧 (type=0x05, 主机 -> 从机):
 *   当主机检测到连接的 WiFi SSID/密码与上次发送的不一致时发送,
 *   payload 字段按序排列:
 *     [0]      ssid_len     SSID 字节数(0~32)
 *     [1..n]   ssid         SSID 字符(不含 '\0')
 *     [n+1]    pwd_len      密码字节数(0~64)
 *     [n+2..]  password     密码字符(不含 '\0')
 *   最大 payload = 1 + 32 + 1 + 64 = 98 字节。
 *
 * 接收侧为单槽缓存: 后台任务解析到新的完整状态帧时立即覆盖上一帧,
 * 不保留历史帧,robot_recv_mesg_ex 始终读到最新一帧状态。
 * ================================================================ */
#define ROBOT_FRAME_HEAD1          0xAA
#define ROBOT_FRAME_HEAD2          0x55
#define ROBOT_FRAME_MAX_PAYLOAD    32

typedef enum {
    ROBOT_FRAME_CMD       = 0x01,  /* 命令帧(主机 -> 从机) */
    ROBOT_FRAME_STATE     = 0x02,  /* 状态帧(从机 -> 主机) */
    ROBOT_FRAME_WIFI_INFO = 0x05,  /* WiFi信息帧(主机 -> 从机) */
} robot_frame_type_t;

typedef enum {
    ROBOT_CMD_FORWARD    = 0x01,  /* 前进 */
    ROBOT_CMD_BACKWARD   = 0x02,  /* 后退 */
    ROBOT_CMD_TURN_LEFT  = 0x03,  /* 左转 */
    ROBOT_CMD_TURN_RIGHT = 0x04,  /* 右转 */
    ROBOT_CMD_STOP       = 0x05,  /* 停止 */
    ROBOT_CMD_GET_STATUS = 0x06,  /* 查询状态(无参数) */
} robot_cmd_t;

/* 状态帧 payload 布局见文件顶部协议注释(解析按字段顺序推进,不依赖固定索引) */
#define ROBOT_STATUS_FULL_LEN        18

/* 舵机角度 0xFFFF 表示未连接 */
#define ROBOT_SERVO_NOT_CONNECTED 0xFFFF

/* 运行状态 / 错误码 */
typedef enum {
    ROBOT_STATUS_IDLE      = 0,  /* 空闲 */
    ROBOT_STATUS_RUNNING   = 1,  /* 运行中 */
    ROBOT_STATUS_FAULT     = 2,  /* 异常 */
    ROBOT_STATUS_ESTOP     = 3,  /* 急停 */
} robot_status_t;

typedef enum {
    ROBOT_ERR_NONE       = 0,  /* 无错误 */
    ROBOT_ERR_OVERCURRENT= 1,  /* 过流 */
    ROBOT_ERR_OVERTEMP   = 2,  /* 过温 */
    ROBOT_ERR_COMM       = 3,  /* 通信异常 */
    ROBOT_ERR_STALL      = 4,  /* 堵转 */
    ROBOT_ERR_UNDERVOLT  = 5,  /* 欠压 */
} robot_error_t;

/* 解析后的最新状态(后台接收任务持续维护,单槽:只保留最新一帧) */
typedef struct {
    bool     valid;            /* 是否收到过状态帧 */
    uint8_t  status;           /* 运行状态 robot_status_t */
    uint8_t  error_code;       /* 错误码 robot_error_t */
    bool     has_voltage;      /* 是否包含电压字段 */
    uint16_t voltage_mv;       /* 电源电压,单位 mV */
    bool     has_temperature;  /* 是否包含温度字段 */
    int8_t   temperature;      /* 板温,单位 ℃ */
    bool     has_servo[4];     /* 各舵机是否已连接: 0左手臂 1右手臂 2脖子俯仰 3脖子转动 */
    uint16_t servo_angle[4];   /* 各舵机角度,单位 0.1° */
    bool     has_wheel_speed[2]; /* 各轮是否包含转速: 0左轮 1右轮 */
    int16_t  wheel_speed[2];   /* 各轮转速,单位 rpm,负值=反转 */
    bool     has_battery;      /* 是否包含电量字段 */
    uint8_t  battery_percent;  /* 剩余电量 0~100 */
} robot_state_t;

/* 查询字段掩码(用于选择性播报,可组合) */
#define ROBOT_FIELD_STATUS      (1u << 0)  /* 运行状态 */
#define ROBOT_FIELD_ERROR       (1u << 1)  /* 错误码 */
#define ROBOT_FIELD_VOLTAGE     (1u << 2)  /* 电源电压 */
#define ROBOT_FIELD_TEMPERATURE (1u << 3)  /* 板温 */
#define ROBOT_FIELD_SERVO       (1u << 4)  /* 各舵机角度 */
#define ROBOT_FIELD_SPEED       (1u << 5)  /* 左右轮转速 */
#define ROBOT_FIELD_BATTERY     (1u << 6)  /* 剩余电量 */
#define ROBOT_FIELD_ALL         0xFFFFFFFFu

/* 查询状态后等待从机应答的最长时间(ms)。
 * 注意: robot_recv_mesg_ex 在 MCP 工具回调(主线程)中执行,
 * 等待时间需要控制在该量级内,避免阻塞主事件循环。 */
#define ROBOT_STATUS_WAIT_MS    20

/* WiFi 信息同步参数: 后台任务以短间隔轮询连接状态,
 * 检测到"断开->连接"跃迁(配网成功/重连)时立即发送一次 WiFi 信息帧;
 * 另每 ROBOT_WIFI_SYNC_INTERVAL_MS 周期兜底检查一次,捕获运行中凭据变化。 */
#define ROBOT_WIFI_POLL_INTERVAL_MS  500
#define ROBOT_WIFI_SYNC_INTERVAL_MS  30000

/* 函数声明 */
void uart_init(void); /* 初始化串口并启动后台接收任务 */
bool robot_send_command(const char* data); /* 字符串动作 -> 动作码 -> 组帧发送,成功返回 true */
int robot_recv_mesg(char* const data, int max_len); /* 查询最新状态并格式化为全量中文自然语言,返回写入长度 */
int robot_recv_mesg_ex(char* const data, int max_len, uint32_t fields_mask); /* 按字段掩码选择性格式化,返回写入长度 */
bool robot_get_state(robot_state_t* out); /* 读取最新状态(非阻塞),成功返回 true */
bool robot_get_state_seq(robot_state_t* out, uint32_t* seq); /* 读取最新状态及更新序号(非阻塞) */
void robot_request_status(void); /* 仅发送 GET_STATUS 查询帧,不等待应答(非阻塞) */

#ifdef __cplusplus
}
#endif

#endif
