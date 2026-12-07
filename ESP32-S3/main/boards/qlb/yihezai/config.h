#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>
#include <driver/uart.h>

// ===================== 音频配置 =====================
#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// AEC 回声消除（ES7210 参考通道）
#define AUDIO_INPUT_REFERENCE    true

// 麦克风模拟增益（dB），两路麦克风相同
#define AUDIO_INPUT_GAIN         30.0f

// 同时采集第二路麦克风（原理图 MIC2 → ES7210 MIC2）。
// 采集布局变为 “MIC1, 参考, MIC2” 三通道；改回 false 即恢复单麦采集。
#define AUDIO_INPUT_DUAL_MIC     true

// I2S 引脚
#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_16
#define AUDIO_I2S_GPIO_WS   GPIO_NUM_3
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_6
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_1
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_15

// 音频编解码器 I2C
#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_7
#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_8
#define AUDIO_CODEC_ES8311_ADDR  ES8311_CODEC_DEFAULT_ADDR   // 0x18
#define AUDIO_CODEC_ES7210_ADDR  ES7210_CODEC_DEFAULT_ADDR   // 0x40

// NS4150B 功放 CTRL 通过 R18(10k) 上拉始终使能，无 GPIO 控制
#define AUDIO_CODEC_PA_PIN       GPIO_NUM_NC

// ===================== 按键 =====================
#define BOOT_BUTTON_GPIO        GPIO_NUM_0   // SW1

// ===================== 显示屏 (GC9A01) =====================
#define DISPLAY_WIDTH   240
#define DISPLAY_HEIGHT  240

// 镜像/旋转/颜色反转
#define DISPLAY_MIRROR_X       true
#define DISPLAY_MIRROR_Y       false
#define DISPLAY_SWAP_XY        false
#define DISPLAY_INVERT_COLOR   true
#define DISPLAY_RGB_ORDER      LCD_RGB_ELEMENT_ORDER_BGR
#define DISPLAY_SPI_MODE       0

// 偏移量（GC9A01 240x240 无偏移）
#define DISPLAY_OFFSET_X  0
#define DISPLAY_OFFSET_Y  0

// SPI 引脚（两屏共享 MOSI/SCLK/DC/RST，仅 CS 不同）
#define DISPLAY_MOSI_PIN   GPIO_NUM_11
#define DISPLAY_CLK_PIN    GPIO_NUM_12
#define DISPLAY_CS_PIN     GPIO_NUM_10   // 片选（主屏/右眼）
#define DISPLAY_CS2_PIN    GPIO_NUM_9    // 片选（副屏/左眼，strapping pin）
#define DISPLAY_DC_PIN     GPIO_NUM_17
#define DISPLAY_RST_PIN    GPIO_NUM_18

// 背光 (GPIO38 → Q2/Q4 SS8050 NPN, 高电平有效)
#define DISPLAY_BACKLIGHT_PIN            GPIO_NUM_38
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT  false

// 眼睛动画调试覆盖层：1=在双眼屏顶部显示 "N fps | 情绪" 调试标签，0=关闭（正式固件）
#define EYE_GIF_DEBUG_OVERLAY            0
// 帧间隔下限（ms）= 帧率上限：素材中的快帧被拉长到此值（慢帧原样），降帧省 CPU
#define EYE_GIF_MIN_FRAME_INTERVAL_MS    80

// ===================== 机器人 UART（舵机板从机） =====================
#define GPIO_UART_TX  GPIO_NUM_4
#define GPIO_UART_RX  GPIO_NUM_5
#define GPIO_UART_NUM  UART_NUM_1

// ===================== 扩展 =====================
#define BUILTIN_LED_GPIO   GPIO_NUM_NC

#endif // _BOARD_CONFIG_H_
