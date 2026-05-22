/******************************************************************************
 * MySensor.ino - ESP32 多传感器采集系统
 *
 * 传感器: DS18B20 (温度) + KY-026 (火焰) + MQ-2 (烟雾) + 蜂鸣器
 *
 * 三种电源模式 (在 config.h 中切换):
 *   0 = 正常模式     - WiFi 常连, 5s 采集, 30s 批量推送
 *   1 = 低功耗模式   - WiFi 按需, 60s 采集, 5min 批量推送
 *   2 = 深度睡眠模式 - ~10μA, 5min 唤醒, RTC 内存跨周期缓存
 *
 * 功能特性:
 *   - 变化率检测: 数值变化超过阈值才记录, 减少冗余
 *   - 批量上传: 多条采集数据合并为一次 MQTT 推送
 *   - 心跳保活: 无变化时也定时上报在线状态
 *   - 传感器在线状态: 每条数据包含在线标识
 *
 * 所需库 (通过 Arduino Library Manager 安装):
 *   - PubSubClient   by Nick O'Leary
 *   - ArduinoJson    by Benoit Blanchon
 *   - OneWire        by Jim Studt (DS18B20 时需要)
 *   - DallasTemperature by Miles Burton (DS18B20 时需要)
 ******************************************************************************/

#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "config.h"

// ===================== 传感器数据结构 =====================
struct SensorConfig {
  const char* name;         // 传感器名称 (中文)
  const char* code;         // 传感器代号 (英文)
  const char* unit;         // 数据单位
  uint8_t pin;              // 引脚编号
  float lastValue;          // 上次采集值 (用于变化率检测)
  float threshold;          // 变化率阈值
};

// ===================== 全局变量 =====================
WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);

// 传感器配置表 (可扩展)
static SensorConfig sensors[] = {
  {"温度", "temp",  "°C",   PIN_TEMP,     NAN, THRESHOLD_TEMP},
  {"火焰", "flame", "bin",  PIN_FLAME_AO, NAN, (float)THRESHOLD_FLAME},
  {"烟雾", "smoke", "ppm",  PIN_SMOKE_AO, NAN, (float)THRESHOLD_SMOKE},
};
static const int NUM_SENSORS = sizeof(sensors) / sizeof(sensors[0]);

// ===================== 批次缓存区 =====================
// 深度睡眠模式使用 RTC 内存 (跨睡眠周期保留)
// 其他模式使用普通 DRAM

#if POWER_MODE == 2
  // ---- 深度睡眠: RTC 内存 (跨睡眠周期保留) ----
  RTC_DATA_ATTR uint8_t      batchCount = 0;
  RTC_DATA_ATTR unsigned long batchTimestamps[MAX_BATCHES];
  RTC_DATA_ATTR float        batchValues[MAX_BATCHES][NUM_SENSORS];
  RTC_DATA_ATTR uint32_t     seqNumber = 0;
  RTC_DATA_ATTR uint32_t     bootCount = 0;
  RTC_DATA_ATTR uint32_t     lastPublishBoot = 0;  // 上次推送时的 bootCount
#else
  // ---- 正常/低功耗: 普通内存 ----
  uint8_t      batchCount = 0;
  unsigned long batchTimestamps[MAX_BATCHES];
  float        batchValues[MAX_BATCHES][NUM_SENSORS];
  unsigned long lastPublishTime = 0;
  uint32_t     seqNumber = 0;
#endif

// 时间追踪
static unsigned long lastCollectTime = 0;
static unsigned long lastHeartbeatTime = 0;

// ===================================================================
//  传感器读取函数 (暂存根, 接入真实传感器后替换)
// ===================================================================

static float readTemperature() {
  // TODO: 接入 DS18B20 时取消注释以下代码
  /*
  static DallasTemperature ds(&oneWire);
  static bool init = false;
  if (!init) { ds.begin(); init = true; }
  ds.requestTemperatures();
  float t = ds.getTempCByIndex(0);
  if (t > -55 && t < 125) return t;
  return NAN;
  */

  // === 暂存根: 模拟 24.0~26.0°C 之间缓慢波动 ===
  static float sim = 25.0f;
  sim += (random(-50, 50) / 100.0f);
  if (sim < 24.0f) sim = 24.0f;
  if (sim > 26.0f) sim = 26.0f;
  return sim;
}

static float readFlame() {
  // 火焰传感器: 模拟值越低表示火焰越近
  // TODO: 接真实传感器后直接 return analogRead(PIN_FLAME_AO);
  int raw = analogRead(PIN_FLAME_AO);
  return (float)raw;
}

static float readSmoke() {
  // 烟雾传感器: MQ-2 原始 ADC 值
  // TODO: 接真实传感器后直接 return analogRead(PIN_SMOKE_AO);
  int raw = analogRead(PIN_SMOKE_AO);
  return (float)raw;
}

static float readSensor(int idx) {
  switch (idx) {
    case 0: return readTemperature();
    case 1: return readFlame();
    case 2: return readSmoke();
    default: return NAN;
  }
}

// ===================================================================
//  蜂鸣器
// ===================================================================

static void beepBuzzer(int times, int msOn, int msOff) {
#if POWER_MODE < 2   // 深度睡眠模式不响 (唤醒时间太短)
  for (int i = 0; i < times; i++) {
    digitalWrite(PIN_BUZZER, HIGH);
    delay(msOn);
    digitalWrite(PIN_BUZZER, LOW);
    if (i < times - 1) delay(msOff);
  }
#endif
}

// ===================================================================
//  WiFi 管理
// ===================================================================

static bool wifiConnect() {
  if (WiFi.status() == WL_CONNECTED) return true;

  Serial.print("[WiFi] 连接中");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_TIMEOUT_MS) {
    delay(200);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf(" OK (IP: %s)\n", WiFi.localIP().toString().c_str());
    return true;
  }
  Serial.println(" 失败");
  return false;
}

static void wifiDisconnect() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  Serial.println("[WiFi] 已断开 (省电)");
}

// ===================================================================
//  MQTT 管理
// ===================================================================

static bool mqttConnect() {
  if (mqttClient.connected()) return true;

  mqttClient.setServer(MQTT_HOST, MQTT_PORT);
  mqttClient.setBufferSize(MQTT_BUFFER_SIZE);

  // 遗嘱消息: 设备离线
  String willJson;
  StaticJsonDocument<128> willDoc;
  willDoc["d"] = DEVICE_ID;
  willDoc["o"] = 0;
  serializeJson(willDoc, willJson);

  Serial.print("[MQTT] 连接中");
  if (mqttClient.connect(DEVICE_ID, MQTT_USER, MQTT_PASS,
                         MQTT_TOPIC_STATUS, 1, true, willJson.c_str())) {
    Serial.println(" OK");

    // 发布在线状态 (保留消息)
    StaticJsonDocument<128> statusDoc;
    statusDoc["d"] = DEVICE_ID;
    statusDoc["o"] = 1;
    char statusBuf[128];
    serializeJson(statusDoc, statusBuf);
    mqttClient.publish(MQTT_TOPIC_STATUS, statusBuf, true);
    return true;
  }
  Serial.printf(" 失败 (rc=%d)\n", mqttClient.state());
  return false;
}

// ===================================================================
//  批次管理: 添加采集数据
// ===================================================================

static void addToBatch(unsigned long timestamp, float values[]) {
  if (batchCount >= MAX_BATCHES) {
    Serial.println("[批次] 缓存已满, 丢弃本次采集");
    return;
  }
  uint8_t i = batchCount;
  batchTimestamps[i] = timestamp;
  for (int j = 0; j < NUM_SENSORS; j++) {
    batchValues[i][j] = values[j];
  }
  batchCount++;
  Serial.printf("[批次] 添加 #%d (共 %d/%d)\n", i, batchCount, MAX_BATCHES);
}

// ===================================================================
//  批次管理: MQTT 批量推送
// ===================================================================

static void batchPublish() {
  if (batchCount == 0) return;

  if (!wifiConnect()) {
    Serial.println("[WiFi] 无法连接, 保留缓存下次再发");
    return;
  }
  if (!mqttConnect()) {
    Serial.println("[MQTT] 无法连接, 保留缓存下次再发");
    return;
  }

  StaticJsonDocument<4096> doc;
  doc["d"] = DEVICE_ID;
  doc["m"] = POWER_MODE;
  doc["sq"] = ++seqNumber;

  JsonArray batches = doc.createNestedArray("b");

  for (uint8_t i = 0; i < batchCount; i++) {
    JsonObject entry = batches.createNestedObject();
    entry["t"] = batchTimestamps[i];

    JsonArray sArr = entry.createNestedArray("s");
    for (int j = 0; j < NUM_SENSORS; j++) {
      float v = batchValues[i][j];
      bool online = !isnan(v);
      // 火焰传感器的 "在线" 判定: ADC 在合理范围内
      if (j == 1 && (v < 0 || v > 4095)) online = false;
      if (j == 2 && (v < 0 || v > 4095)) online = false;

      JsonObject sv = sArr.createNestedObject();
      sv["n"] = sensors[j].name;
      sv["c"] = sensors[j].code;
      sv["v"] = (j == 0) ? serialized(String(v, 1)) : serialized(String((int)v));
      sv["u"] = sensors[j].unit;
      sv["o"] = online ? 1 : 0;
    }
  }

  char mqttBuf[MQTT_BUFFER_SIZE];
  size_t len = serializeJson(doc, mqttBuf);

  if (mqttClient.publish(MQTT_TOPIC_DATA, mqttBuf, false)) {
    Serial.printf("[MQTT] 推送成功: %d 条采集, %d 字节\n", batchCount, len);
    Serial.printf("  Payload: %s\n", mqttBuf);
#if POWER_MODE == 2
    lastPublishBoot = bootCount;
#else
    lastPublishTime = millis();
#endif
    batchCount = 0;
  } else {
    Serial.println("[MQTT] 推送失败, 下次重试");
    mqttClient.flush();  // 清理缓冲区
  }
}

// ===================================================================
//  采集逻辑: 变化率检测 + 心跳
// ===================================================================

static bool hasChanged(int idx, float newVal) {
  float old = sensors[idx].lastValue;
  if (isnan(old)) return true;
  return fabs(newVal - old) >= sensors[idx].threshold;
}

static void collectAndBuffer() {
  float values[NUM_SENSORS];
  bool anyChange = false;
  bool anyOnline = false;

  Serial.println("--- 采集 ---");

  for (int i = 0; i < NUM_SENSORS; i++) {
    values[i] = readSensor(i);
    bool ok = !isnan(values[i]);
    if (ok) anyOnline = true;

    Serial.printf("  %s: %.1f %s [%s]\n",
                  sensors[i].code, values[i], sensors[i].unit,
                  ok ? "ON" : "OFF");

    if (hasChanged(i, values[i])) {
      anyChange = true;
      sensors[i].lastValue = values[i];
    }
  }

  // 心跳: 长时间无变化也强制记录
  unsigned long now = millis();
  bool heartbeat = (now - lastHeartbeatTime >= HEARTBEAT_INTERVAL_MS);

#if POWER_MODE == 2
  // 深度睡眠: 已唤醒就必定采集 (不检测变化率)
  anyChange = true;
#endif

  if (anyChange || heartbeat) {
    if (heartbeat) {
      lastHeartbeatTime = now;
      Serial.println("  原因: 心跳保活");
    } else {
      Serial.println("  原因: 数值变化");
    }

    if (!anyOnline) {
      Serial.println("  所有传感器离线, 放弃本次采集");
      return;
    }

    addToBatch(now, values);

#if POWER_MODE < 2
    // 判定是否推送 (深度睡眠模式由 setup() 控制推送时机)
    bool timeFlush = (now - lastPublishTime >= BATCH_FLUSH_INTERVAL_MS);
    bool bufFull   = (batchCount >= MAX_BATCHES);
    if (timeFlush || bufFull) {
      Serial.printf("[采集] 触发推送: %s%s\n",
                    timeFlush ? "超时 " : "",
                    bufFull ? "满缓冲" : "");
      batchPublish();
    }
#endif
  } else {
    Serial.println("  无显著变化, 跳过本次缓存");
  }

  // 报警检测 (仅在正常/低功耗模式)
#if POWER_MODE < 2
  if (values[1] < ALARM_FLAME_THRESHOLD || values[2] > ALARM_SMOKE_THRESHOLD) {
    Serial.println("!!! 报警触发 !!!");
    beepBuzzer(5, 150, 100);
  }
#endif
}

// ===================================================================
//  电源管理
// ===================================================================

#if POWER_MODE == 2

static void powerEnterDeepSleep() {
  Serial.println("[电源] 进入深度睡眠...");
  Serial.flush();

  digitalWrite(PIN_BUZZER, LOW);
  digitalWrite(PIN_LED, LOW);

  // 关闭外设
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  esp_sleep_enable_timer_wakeup(COLLECT_INTERVAL_MS * 1000ULL);
  esp_deep_sleep_start();
  // 不会执行到这里
}

#endif // POWER_MODE == 2

// ===================================================================
//  Setup
// ===================================================================

void setup() {
  Serial.begin(115200);
  delay(200);

  // 初始化引脚
  pinMode(PIN_FLAME_DO, INPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_LED, OUTPUT);

#if POWER_MODE == 2
  bootCount++;
  Serial.printf("\n===== MySensor [深度睡眠] Boot #%lu =====\n", bootCount);
  Serial.printf("缓存批次: %d/%d | 序列号: %u\n", batchCount, MAX_BATCHES, seqNumber);

  // 采集并缓存
  collectAndBuffer();

  // === 决定是否推送: 满缓存 或 超时 ===
  bool shouldPublish = false;

  if (batchCount >= MAX_BATCHES) {
    Serial.printf("[深度睡眠] 缓存已满 (%d/%d), 准备推送\n", batchCount, MAX_BATCHES);
    shouldPublish = true;
  } else {
    uint32_t cyclesElapsed = bootCount - lastPublishBoot;
    unsigned long msElapsed = cyclesElapsed * (unsigned long)COLLECT_INTERVAL_MS;
    if (msElapsed >= BATCH_FLUSH_INTERVAL_MS) {
      Serial.printf("[深度睡眠] 推送超时 (唤醒 %lu 次), 准备推送\n", cyclesElapsed);
      shouldPublish = true;
    }
  }

  if (shouldPublish && batchCount > 0) {
    if (wifiConnect()) {
      mqttConnect();
      batchPublish();
      wifiDisconnect();
    }
  } else {
    Serial.printf("[深度睡眠] 缓存 %d/%d, 继续累积\n", batchCount, MAX_BATCHES);
  }

  // 进入深度睡眠
  powerEnterDeepSleep();
  // 不会到达这里

#else // POWER_MODE == 0 或 1
  Serial.printf("\n===== MySensor [%s] =====\n",
                POWER_MODE == 0 ? "正常模式" : "低功耗模式");

  // 首次采集
  collectAndBuffer();

  // 如果是低功耗模式, 采集完断 WiFi
  if (POWER_MODE == 1 && batchCount == 0) {
    if (mqttClient.connected()) mqttClient.disconnect();
    wifiDisconnect();
  }
#endif
}

// ===================================================================
//  Main Loop (仅正常/低功耗模式)
// ===================================================================

#if POWER_MODE < 2

void loop() {
  unsigned long now = millis();

  // 周期性采集
  if (now - lastCollectTime >= COLLECT_INTERVAL_MS) {
    lastCollectTime = now;
    collectAndBuffer();
  }

  // MQTT 保活 (仅正常模式保持长连)
  if (POWER_MODE == 0) {
    if (mqttClient.connected()) {
      mqttClient.loop();
    } else {
      mqttConnect();
    }
  }

  // 电源管理
  if (POWER_MODE == 1) {
    // 低功耗: 缓存已空时断开 WiFi 省电
    if (batchCount == 0 && mqttClient.connected()) {
      mqttClient.disconnect();
      wifiDisconnect();
    }
    // 采集中会重新连接 WiFi/MQTT, 所以这里用短延时
    delay(1000);
  } else {
    delay(100);
  }
}

#endif // POWER_MODE < 2
