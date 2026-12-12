#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <DFRobot_DHT20.h>
#include <math.h>
#include <Adafruit_NeoPixel.h>

#define LIGHT_COMMAND_MAGIC 0x4C434D31UL
#define LIGHT_STATUS_MAGIC 0x4C535431UL
struct LightCommandPacket {
    uint32_t magic, request_id;
    uint8_t command, reserved[3];
};
struct LightStatusPacket {
    uint32_t magic, request_id;
    float raw;
    uint8_t mode, on, reserved[2];
};
static_assert(sizeof(LightCommandPacket) == 12, "Light command size");
static_assert(sizeof(LightStatusPacket) == 16, "Light status size");


#define SDA_PIN 11
#define SCL_PIN 12
#define ESPNOW_CHANNEL 1
#define ACK_MAGIC 0x41434B31UL
#define FAN_COMMAND_MAGIC 0x46434D31UL
#define FAN_STATUS_MAGIC 0x46535431UL
#define MAX_ATTEMPTS 3
#define ACK_TIMEOUT_MS 1000
#define FAN_S1 6
#define FAN_S2 7
#define FAN_ON_TEMP 30.0f
#define FAN_OFF_TEMP 28.0f

DFRobot_DHT20 dht20;
const uint8_t broadcastAddress[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Do not change SensorPacket or AckPacket: the Waveshare bridge already uses them.
struct SensorPacket { uint32_t seq; float temperature; float humidity; };
struct AckPacket { uint32_t magic; uint32_t seq; };
struct FanCommandPacket {
    uint32_t magic;
    uint32_t request_id;
    uint8_t command; // 0=AUTO, 1=MANUAL ON, 2=MANUAL OFF, 3=STATUS
    uint8_t reserved[3];
};
struct FanStatusPacket {
    uint32_t magic;
    uint32_t request_id;
    uint8_t mode; // 0=AUTO, 1=MANUAL
    uint8_t on;
    uint8_t reserved[2];
};
static_assert(sizeof(SensorPacket) == 12, "Sensor packet layout changed");
static_assert(sizeof(AckPacket) == 8, "ACK packet layout changed");
static_assert(sizeof(FanCommandPacket) == 12, "Fan command layout changed");
static_assert(sizeof(FanStatusPacket) == 12, "Fan status layout changed");

#define LIGHT_LED_PIN 18
#define LIGHT_SENSOR_PIN 1
#define DARK_THRESHOLD 500
#define BRIGHT_THRESHOLD 1500
Adafruit_NeoPixel roomLight(4, LIGHT_LED_PIN, NEO_GRB + NEO_KHZ800);
QueueHandle_t lightQueue = nullptr;
bool lightAutoMode = true, lightOn = false;
float lightRaw = 0;
bool lightValid = false;
uint8_t darkCount = 0, brightCount = 0;
uint32_t lastLightSample = 0, lastLightStatus = 0;
QueueHandle_t ackQueue = nullptr;
QueueHandle_t fanQueue = nullptr;
uint32_t sequenceNumber = 0;
uint32_t successCount = 0;
uint32_t failedCount = 0;
uint32_t retryCount = 0;
bool fanAutoMode = true;
bool fanOn = false;
bool haveValidTemp = false;
float latestTemp = NAN;
unsigned long lastFanStatusMs = 0;

void setFan(bool on) {
    if (fanOn == on) return;
    digitalWrite(FAN_S2, LOW);
    digitalWrite(FAN_S1, on ? HIGH : LOW);
    fanOn = on;
    Serial.println(fanOn ? "FAN ON" : "FAN OFF");
}

void updateAutoFan(float temp) {
    if (!fanAutoMode || isnan(temp)) return;
    if (temp > FAN_ON_TEMP) setFan(true);
    else if (temp < FAN_OFF_TEMP) setFan(false);
}

void sendFanStatus(uint32_t requestId) {
    FanStatusPacket status = {};
    status.magic = FAN_STATUS_MAGIC;
    status.request_id = requestId;
    status.mode = fanAutoMode ? 0 : 1;
    status.on = fanOn ? 1 : 0;
    esp_err_t result = esp_now_send(broadcastAddress,
                                    reinterpret_cast<const uint8_t*>(&status),
                                    sizeof(status));
    if (result != ESP_OK) Serial.println("FAN STATUS TX ERROR");
    lastFanStatusMs = millis();
}

void setRoomLight(bool on) {
    lightOn = on;
    for (int i = 0; i < 4; ++i)
        roomLight.setPixelColor(i, on ? roomLight.Color(255,255,255) : 0);
    roomLight.show();
}
void sendLightStatus(uint32_t id) {
    if (!lightValid) return;
    LightStatusPacket status = {};
    status.magic = LIGHT_STATUS_MAGIC;
    status.request_id = id;
    status.raw = lightRaw;
    status.mode = lightAutoMode ? 0 : 1;
    status.on = lightOn ? 1 : 0;
    if (esp_now_send(broadcastAddress, reinterpret_cast<const uint8_t*>(&status), sizeof(status)) != ESP_OK)
        Serial.println("LIGHT STATUS TX ERROR");
    lastLightStatus = millis();
}
void serviceLight() {
    // Sample independently of DHT20 and ACK retries. No blocking delay here.
    if (!lightValid || millis() - lastLightSample >= 1000) {
        lastLightSample = millis();
        uint32_t sum = 0;
        for (int i = 0; i < 20; ++i) sum += analogRead(LIGHT_SENSOR_PIN);
        lightRaw = sum / 20.0f;
        lightValid = true;
        if (lightAutoMode) {
            if (lightRaw <= DARK_THRESHOLD) {
                if (darkCount < 3) ++darkCount;
                brightCount = 0;
            } else if (lightRaw >= BRIGHT_THRESHOLD) {
                if (brightCount < 3) ++brightCount;
                darkCount = 0;
            } else { darkCount = brightCount = 0; }
            if ((!lightOn && darkCount >= 3) || (lightOn && brightCount >= 3)) {
                setRoomLight(!lightOn);
                Serial.printf("LIGHT AUTO %s raw=%.1f\n", lightOn ? "ON" : "OFF", lightRaw);
                sendLightStatus(0);
            }
        }
    }
    LightCommandPacket cmd;
    while (xQueueReceive(lightQueue, &cmd, 0) == pdTRUE) {
        if (cmd.command != 3) {
            darkCount = brightCount = 0;
            lightAutoMode = cmd.command == 0;
            if (!lightAutoMode) setRoomLight(cmd.command == 1);
        }
        Serial.printf("LIGHT CMD=%u ID=%lu MODE=%s ON=%u\n", cmd.command,
                      (unsigned long)cmd.request_id, lightAutoMode ? "AUTO" : "MANUAL", lightOn ? 1U : 0U);
        sendLightStatus(cmd.request_id);
    }
    if (millis() - lastLightStatus >= 2000) sendLightStatus(0);
}

void onReceive(const uint8_t *mac, const uint8_t *data, int len) {
    if (len == (int)sizeof(AckPacket)) {
        AckPacket ack;
        memcpy(&ack, data, sizeof(ack));
        if (ack.magic == ACK_MAGIC && ackQueue != nullptr)
            xQueueSend(ackQueue, &ack, 0);
    } else if (len == (int)sizeof(FanCommandPacket)) {
        FanCommandPacket cmd;
        memcpy(&cmd, data, sizeof(cmd));
        if (cmd.magic == FAN_COMMAND_MAGIC && cmd.command <= 3 && fanQueue != nullptr)
            xQueueSend(fanQueue, &cmd, 0);
        else if (cmd.magic == LIGHT_COMMAND_MAGIC && cmd.command <= 3 && lightQueue != nullptr) {
            LightCommandPacket lightCmd;
            memcpy(&lightCmd, data, sizeof(lightCmd));
            xQueueSend(lightQueue, &lightCmd, 0);
        }
    }
}

void processFanCommands() {
    serviceLight();
    FanCommandPacket cmd;
    while (xQueueReceive(fanQueue, &cmd, 0) == pdTRUE) {
        if (cmd.command == 0) {
            fanAutoMode = true;
            if (haveValidTemp) updateAutoFan(latestTemp);
        } else if (cmd.command == 1) {
            fanAutoMode = false;
            setFan(true);
        } else if (cmd.command == 2) {
            fanAutoMode = false;
            setFan(false);
        }
        // Query (3) does not change fan state or mode.
        Serial.printf("FAN CMD=%u ID=%lu MODE=%s ON=%u\n", cmd.command,
                      (unsigned long)cmd.request_id,
                      fanAutoMode ? "AUTO" : "MANUAL", fanOn ? 1U : 0U);
        sendFanStatus(cmd.request_id);
    }
}

void waitWithFanService(unsigned long waitMs) {
    unsigned long begin = millis();
    while (millis() - begin < waitMs) {
        processFanCommands();
        if (millis() - lastFanStatusMs >= 10000) sendFanStatus(0);
        delay(20);
    }
}

void setup() {
    Serial.begin(115200);
    digitalWrite(FAN_S1, LOW);
    digitalWrite(FAN_S2, LOW);
    pinMode(FAN_S1, OUTPUT);
    pinMode(FAN_S2, OUTPUT);
    pinMode(LIGHT_SENSOR_PIN, INPUT);
    analogReadResolution(12);
    roomLight.begin();
    roomLight.setBrightness(64);
    setRoomLight(false);
    Serial.println("FAN AUTO READY");
    Serial.println("FAN INITIAL STATE: OFF");
    delay(1500);

    Wire.begin(SDA_PIN, SCL_PIN);
    Wire.setClock(100000);
    if (dht20.begin() != 0) {
        Serial.println("DHT20 INIT FAILED");
        while (true) delay(1000);
    }
    Serial.println("DHT20 INIT SUCCESS");
    ackQueue = xQueueCreate(10, sizeof(AckPacket));
    fanQueue = xQueueCreate(10, sizeof(FanCommandPacket));
    lightQueue = xQueueCreate(10, sizeof(LightCommandPacket));
    if (!ackQueue || !fanQueue || !lightQueue) {
        Serial.println("QUEUE ERROR");
        while (true) delay(1000);
    }

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    if (esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
        Serial.println("CHANNEL ERROR");
        while (true) delay(1000);
    }
    if (esp_now_init() != ESP_OK) {
        Serial.println("ESP-NOW INIT FAILED");
        while (true) delay(1000);
    }
    esp_now_register_recv_cb(onReceive);
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, broadcastAddress, 6);
    peer.channel = ESPNOW_CHANNEL;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;
    if (esp_now_add_peer(&peer) != ESP_OK) {
        Serial.println("ADD PEER FAILED");
        while (true) delay(1000);
    }
    Serial.println("ACK SENDER READY");
    Serial.println("SMART ROOM FAN AUTO/MANUAL READY");
    sendFanStatus(0);
    Serial.println("SMART ROOM LIGHT AUTO/MANUAL READY");
    serviceLight();
}

void loop() {
    processFanCommands();
    float temp = dht20.getTemperature();
    float hum = dht20.getHumidity() * 100.0f;
    if (isnan(temp) || isnan(hum) || temp < -40 || temp > 80 || hum < 0 || hum > 100) {
        Serial.println("INVALID SENSOR DATA");
        waitWithFanService(2000);
        return;
    }
    latestTemp = temp;
    haveValidTemp = true;
    bool oldFanState = fanOn;
    updateAutoFan(temp);
    if (oldFanState != fanOn) {
        Serial.printf("FAN AUTO %s\n", fanOn ? "ON" : "OFF");
        sendFanStatus(0);
    }
    SensorPacket packet = {};
    packet.seq = ++sequenceNumber;
    packet.temperature = temp;
    packet.humidity = hum;

    AckPacket ack;
    while (xQueueReceive(ackQueue, &ack, 0) == pdTRUE) {}
    bool acknowledged = false;
    for (int attempt = 1; attempt <= MAX_ATTEMPTS; attempt++) {
        processFanCommands();
        if (attempt > 1) retryCount++;
        Serial.printf("TX seq=%lu attempt=%d temp=%.2f hum=%.2f\n",
                      (unsigned long)packet.seq, attempt, temp, hum);
        esp_err_t result = esp_now_send(broadcastAddress,
                                        reinterpret_cast<uint8_t*>(&packet),
                                        sizeof(packet));
        if (result != ESP_OK) {
            Serial.println("TX QUEUE ERROR");
            waitWithFanService(100);
            continue;
        }
        unsigned long startTime = millis();
        while (millis() - startTime < ACK_TIMEOUT_MS) {
            processFanCommands();
            if (xQueueReceive(ackQueue, &ack, pdMS_TO_TICKS(50)) == pdTRUE &&
                ack.magic == ACK_MAGIC && ack.seq == packet.seq) {
                acknowledged = true;
                break;
            }
        }
        if (acknowledged) {
            successCount++;
            Serial.printf("ACK OK seq=%lu attempt=%d\n", (unsigned long)packet.seq, attempt);
            break;
        }
        Serial.printf("ACK TIMEOUT seq=%lu\n", (unsigned long)packet.seq);
    }
    if (!acknowledged) {
        failedCount++;
        Serial.printf("DELIVERY FAILED seq=%lu\n", (unsigned long)packet.seq);
    }
    if (sequenceNumber % 10 == 0) {
        Serial.println("======= ACK STATS =======");
        Serial.printf("Success: %lu\nFailed: %lu\nRetries: %lu\n",
                      (unsigned long)successCount, (unsigned long)failedCount,
                      (unsigned long)retryCount);
        Serial.println("=========================");
    }
    waitWithFanService(2000);
}
