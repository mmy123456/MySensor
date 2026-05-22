/******************************************************************************
 * config.h - MySensor 配置文件
 *
 * 修改此文件来配置 WiFi, MQTT, 引脚, 电源模式等参数
 ******************************************************************************/

#ifndef CONFIG_H
#define CONFIG_H

// ===================== WiFi 配置 =====================
#define WIFI_SSID       "your_wifi_ssid"
#define WIFI_PASS       "your_wifi_password"

// ===================== MQTT 配置 =====================
#define MQTT_HOST       "43.245.198.238"
#define MQTT_PORT       1883
#define MQTT_USER       "mmy"
#define MQTT_PASS       "mmy123456"
#define MQTT_TOPIC_DATA "test/data"
#define MQTT_TOPIC_STATUS "test/status"

// ===================== 设备标识 =====================
#define DEVICE_ID       "ESP32_SENSOR_01"
#define DEVICE_NAME     "MySensor"

// ===================== 电源模式选择 =====================
// 0 = 正常模式: WiFi 常连, 高频采集 (功耗最高)
// 1 = 低功耗模式: WiFi 按需连接, 延长采集间隔
// 2 = 深度睡眠模式: 几乎不耗电 (~10μA), 定期唤醒采集
#define POWER_MODE      2

// ===================== 传感器引脚定义 =====================
// 后续可根据实际接线优化调整
#define PIN_TEMP        4       // DS18B20 数据引脚 (单总线, 需 4.7kΩ 上拉)
#define PIN_FLAME_AO    34      // 火焰传感器 模拟输出 (ADC 输入)
#define PIN_FLAME_DO    35      // 火焰传感器 数字输出 (GPIO 输入)
#define PIN_SMOKE_AO    32      // 烟雾传感器 模拟输出 (ADC 输入)
#define PIN_BUZZER      16      // 蜂鸣器 (数字输出)
#define PIN_LED         2       // 板载 LED (数字输出)

// ===================== 采集间隔 (毫秒) =====================
#if POWER_MODE == 0
  #define COLLECT_INTERVAL_MS    5000        // 正常模式: 5 秒采集一次
  #define BATCH_FLUSH_INTERVAL_MS 30000      // 30 秒强制推送一次
#elif POWER_MODE == 1
  #define COLLECT_INTERVAL_MS    60000       // 低功耗: 60 秒采集一次
  #define BATCH_FLUSH_INTERVAL_MS 300000     // 5 分钟强制推送一次
#else
  #define COLLECT_INTERVAL_MS    300000      // 深度睡眠: 5 分钟唤醒一次
  #define BATCH_FLUSH_INTERVAL_MS 1800000    // 30 分钟强制推送一次
#endif

// ===================== 批量上传设置 =====================
#define MAX_BATCHES     5           // 最多累积 N 次采集后批量发送
#define MQTT_BUFFER_SIZE 4096      // MQTT 缓冲区 (支持大报文)

// ===================== 变化率阈值 =====================
// 数值变化超过此阈值才记录 (减少冗余数据)
#define THRESHOLD_TEMP   0.5f       // 温度: 0.5°C
#define THRESHOLD_FLAME  50         // 火焰: ADC 变化 50
#define THRESHOLD_SMOKE  30         // 烟雾: ADC 变化 30

// ===================== 心跳上报 =====================
// 即使数值无变化, 也至少每隔此时间记录一次 (确认设备在线)
#define HEARTBEAT_INTERVAL_MS  300000  // 5 分钟

// ===================== 报警阈值 =====================
#define ALARM_SMOKE_THRESHOLD  800       // 烟雾 ADC > 800 触发蜂鸣器
#define ALARM_FLAME_THRESHOLD  500       // 火焰 ADC < 500 触发蜂鸣器 (有火)

// ===================== WiFi 超时 =====================
#define WIFI_TIMEOUT_MS     15000    // WiFi 连接超时 15 秒

#endif // CONFIG_H
