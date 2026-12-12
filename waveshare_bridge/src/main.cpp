
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <esp_now.h>
#include <esp_wifi.h>

#define RELAY_CH1 1
#define ESPNOW_CHANNEL 1
#define ACK_MAGIC 0x41434B31UL
#define FAN_COMMAND_MAGIC 0x46434D31UL
#define FAN_STATUS_MAGIC 0x46535431UL

struct FanCommandPacket {
    uint32_t magic;
    uint32_t request_id;
    uint8_t command;
    uint8_t reserved[3];
};
struct FanStatusPacket {
    uint32_t magic;
    uint32_t request_id;
    uint8_t mode;
    uint8_t on;
    uint8_t reserved[2];
};
static_assert(sizeof(FanCommandPacket) == 12, "Fan command size");
static_assert(sizeof(FanStatusPacket) == 12, "Fan status size");

const char* AP_SSID = "SmartRoom_Local_ESP32";
const char* AP_PASSWORD = "RoomDemo2026!";

WebServer server(80);

struct SensorPacket {
    uint32_t seq;
    float temperature;
    float humidity;
};

struct AckPacket {
    uint32_t magic;
    uint32_t seq;
};

struct RxEvent {
    SensorPacket packet;
    uint8_t senderMac[6];
};

QueueHandle_t rxQueue = nullptr;
QueueHandle_t fanStatusQueue = nullptr;
uint8_t lastYoloMac[6] = {};
bool yoloKnown = false;
uint32_t fanNextRequestId = 1;

bool relayState = false;
bool sensorReceived = false;

float latestTemp = 0.0f;
float latestHum = 0.0f;
uint32_t latestSeq = 0;
uint32_t lastSensorMs = 0;

String commandBuffer;

// ==================== WEB PAGE ====================

const char WEB_PAGE[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport"
      content="width=device-width, initial-scale=1">

<title>Smart Room Local Control</title>

<style>
body {
    font-family: Arial, sans-serif;
    background: #f1f5f9;
    margin: 0;
    padding: 24px;
    color: #172033;
}
.container {
    max-width: 700px;
    margin: auto;
}
h1 { margin-bottom: 4px; }
.subtitle { color: #64748b; }

.grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 14px;
    margin-top: 24px;
}
.card {
    background: white;
    padding: 22px;
    border-radius: 14px;
    box-shadow: 0 2px 8px #00000012;
}
.label { color: #64748b; }
.value {
    font-size: 32px;
    font-weight: bold;
    margin-top: 12px;
}
.control { margin-top: 14px; }
button {
    padding: 14px 24px;
    border: none;
    border-radius: 8px;
    font-size: 16px;
    cursor: pointer;
    margin: 6px 6px 6px 0;
}
.on { background: #16a34a; color: white; }
.off { background: #334155; color: white; }
#connection { color: #64748b; }

@media(max-width: 480px) {
    .grid { grid-template-columns: 1fr; }
}
</style>
</head>

<body>
<div class="container">

<h1>Smart Room Local Control</h1>
<div class="subtitle">
Waveshare ESP32-S3 | On-device Web Server
</div>

<div class="grid">
    <div class="card">
        <div class="label">Temperature</div>
        <div class="value" id="temp">--</div>
    </div>

    <div class="card">
        <div class="label">Humidity</div>
        <div class="value" id="hum">--</div>
    </div>
</div>

<div class="card control">
    <h2>Relay CH1</h2>
    <div class="value" id="relay">--</div>

    <button class="on" onclick="setRelay('on')">
        Turn ON
    </button>

    <button class="off" onclick="setRelay('off')">
        Turn OFF
    </button>

    <p id="connection">Connecting...</p>
</div>

</div>

<script>
async function refreshData() {
    try {
        const response = await fetch(
            '/api/status',
            {cache: 'no-store'}
        );

        if (!response.ok) throw Error("HTTP error");

        const data = await response.json();

        document.getElementById('temp').textContent =
            data.sensor_online
                ? data.temperature.toFixed(2) + ' C'
                : '--';

        document.getElementById('hum').textContent =
            data.sensor_online
                ? data.humidity.toFixed(2) + ' %'
                : '--';

        document.getElementById('relay').textContent =
            data.relay_ch1 ? 'ON' : 'OFF';

        document.getElementById('connection').textContent =
            data.sensor_online
                ? 'Sensor online | seq=' + data.seq
                : 'Waiting for sensor data';

    } catch (error) {
        document.getElementById('connection').textContent =
            'Web server disconnected';
    }
}

async function setRelay(command) {
    try {
        const response = await fetch(
            '/api/relay/' + command,
            {method: 'POST'}
        );

        if (!response.ok) throw Error("Command failed");

        await refreshData();
    } catch (error) {
        alert('Relay command failed');
    }
}

refreshData();
setInterval(refreshData, 2000);
</script>

</body>
</html>
)HTML";

// ==================== RELAY ====================

void printRelayState() {
    Serial.print("{\"relay_ch1\":");
    Serial.print(relayState ? "true" : "false");
    Serial.println("}");
}

void setRelay(bool state) {
    digitalWrite(RELAY_CH1, state ? HIGH : LOW);
    relayState = state;
    printRelayState();
}

// ==================== WEB API ====================

void handleStatus() {
    bool online = sensorReceived &&
                  (millis() - lastSensorMs < 10000);

    String json = "{";

    json += "\"sensor_online\":";
    json += online ? "true" : "false";

    json += ",\"temperature\":";
    json += String(latestTemp, 2);

    json += ",\"humidity\":";
    json += String(latestHum, 2);

    json += ",\"seq\":";
    json += String(latestSeq);

    json += ",\"relay_ch1\":";
    json += relayState ? "true" : "false";

    json += "}";

    server.send(200, "application/json", json);
}

void handleRelayOn() {
    setRelay(true);
    handleStatus();
}

void handleRelayOff() {
    setRelay(false);
    handleStatus();
}

// ==================== SERIAL ====================

void sendFanCommand(const String &cmd) {
    if (!yoloKnown || !esp_now_is_peer_exist(lastYoloMac)) {
        Serial.println("{\"fan_error\":\"no_yolo_peer\"}");
        return;
    }
    FanCommandPacket packet = {};
    packet.magic = FAN_COMMAND_MAGIC;
    packet.request_id = fanNextRequestId++;
    if (cmd == "FAN AUTO") packet.command = 0;
    else if (cmd == "FAN ON") packet.command = 1;
    else if (cmd == "FAN OFF") packet.command = 2;
    else if (cmd == "FAN STATUS") packet.command = 3;
    else {
        Serial.println("{\"fan_error\":\"invalid_command\"}");
        return;
    }
    esp_err_t result = esp_now_send(lastYoloMac,
                                     reinterpret_cast<uint8_t*>(&packet), sizeof(packet));
    if (result != ESP_OK) Serial.println("{\"fan_error\":\"send_failed\"}");
    else Serial.printf("FAN TX QUEUED request=%lu command=%u\n",
                       (unsigned long)packet.request_id, packet.command);
}

void processFanStatuses() {
    FanStatusPacket status = {};
    while (xQueueReceive(fanStatusQueue, &status, 0) == pdTRUE) {
        Serial.printf("{\"fan_mode\":\"%s\",\"fan_on\":%s,\"fan_request_id\":%lu}\n",
                     status.mode == 0 ? "AUTO" : "MANUAL",
                     status.on ? "true" : "false", (unsigned long)status.request_id);
    }
}

void processCommand(String cmd) {
    cmd.trim();
    cmd.toUpperCase();

    if (cmd.startsWith("FAN ")) {
        sendFanCommand(cmd);
        return;
    }
    if (cmd == "ON") {
        setRelay(true);
    }
    else if (cmd == "OFF") {
        setRelay(false);
    }
    else if (cmd == "STATUS") {
        printRelayState();
    }
    else if (cmd.length() > 0) {
        Serial.println("UNKNOWN COMMAND");
    }
}

void checkSerialCommands() {
    while (Serial.available()) {
        char c = Serial.read();

        if (c == '\n') {
            processCommand(commandBuffer);
            commandBuffer = "";
        }
        else if (c != '\r') {
            if (commandBuffer.length() < 32) {
                commandBuffer += c;
            }
        }
    }
}

// ==================== ESP-NOW ====================

void onReceive(const uint8_t *mac,
               const uint8_t *data,
               int len) {

    if (len == sizeof(FanStatusPacket)) {
        FanStatusPacket status = {};
        memcpy(&status, data, sizeof(status));
        if (status.magic == FAN_STATUS_MAGIC) {
            if (fanStatusQueue != nullptr) xQueueSend(fanStatusQueue, &status, 0);
            return;
        }
    }
    if (len != sizeof(SensorPacket)) return;

    RxEvent event = {};

    memcpy(&event.packet, data, sizeof(SensorPacket));
    memcpy(event.senderMac, mac, 6);

    if (rxQueue != nullptr) {
        xQueueSend(rxQueue, &event, 0);
    }
}

void processEspNow() {
    RxEvent event;

    if (xQueueReceive(
            rxQueue, &event,
            pdMS_TO_TICKS(5)) != pdTRUE) {
        return;
    }

    // Register sender for ACK
    if (!esp_now_is_peer_exist(event.senderMac)) {
        esp_now_peer_info_t peer = {};

        memcpy(peer.peer_addr, event.senderMac, 6);
        peer.channel = ESPNOW_CHANNEL;
        peer.ifidx = WIFI_IF_STA;
        peer.encrypt = false;

        if (esp_now_add_peer(&peer) != ESP_OK) {
            Serial.println("ACK PEER ERROR");
            return;
        }
    }

    memcpy(lastYoloMac, event.senderMac, 6);
    yoloKnown = true;
    SensorPacket packet = event.packet;

    latestTemp = packet.temperature;
    latestHum = packet.humidity;
    latestSeq = packet.seq;
    lastSensorMs = millis();
    sensorReceived = true;

    // Keep previous output format for Python Gateway
    Serial.printf(
        "RX seq=%lu temp=%.2f hum=%.2f\n",
        (unsigned long)packet.seq,
        packet.temperature,
        packet.humidity
    );

    // Send ACK to YoloUNO
    AckPacket ack = {ACK_MAGIC, packet.seq};

    esp_err_t result = esp_now_send(
        event.senderMac,
        (uint8_t *)&ack,
        sizeof(ack)
    );

    if (result == ESP_OK) {
        Serial.printf(
            "ACK TX QUEUED seq=%lu\n",
            (unsigned long)packet.seq
        );
    }
    else {
        Serial.println("ACK SEND ERROR");
    }
}

// ==================== SETUP ====================

void setup() {
    digitalWrite(RELAY_CH1, LOW);
    pinMode(RELAY_CH1, OUTPUT);

    Serial.begin(115200);
    delay(1500);

    commandBuffer.reserve(32);

    rxQueue = xQueueCreate(20, sizeof(RxEvent));
    fanStatusQueue = xQueueCreate(12, sizeof(FanStatusPacket));

    if (rxQueue == nullptr || fanStatusQueue == nullptr) {
        Serial.println("QUEUE ERROR");
        while (true) delay(1000);
    }

    // Enable AP + STA for ESP-NOW
    WiFi.mode(WIFI_AP_STA);

    if (!WiFi.softAP(
            AP_SSID,
            AP_PASSWORD,
            ESPNOW_CHANNEL,
            0,
            2)) {
        Serial.println("SOFTAP FAILED");
        while (true) delay(1000);
    }

    // SoftAP is fixed on channel 1.
    // Do not connect STA to another Wi-Fi router.
    uint8_t currentChannel = 0;
    wifi_second_chan_t secondChannel;

    if (esp_wifi_get_channel(
            &currentChannel,
            &secondChannel) != ESP_OK ||
        currentChannel != ESPNOW_CHANNEL) {
        Serial.println("WIFI CHANNEL ERROR");
        while (true) delay(1000);
    }

    if (esp_now_init() != ESP_OK) {
        Serial.println("ESP-NOW INIT ERROR");
        while (true) delay(1000);
    }

    esp_now_register_recv_cb(onReceive);

    // Register Web Server routes
    server.on("/", HTTP_GET, []() {
        server.send(200, "text/html", WEB_PAGE);
    });

    server.on("/api/status",
              HTTP_GET, handleStatus);

    server.on("/api/relay/on",
              HTTP_POST, handleRelayOn);

    server.on("/api/relay/off",
              HTTP_POST, handleRelayOff);

    server.onNotFound([]() {
        server.send(404, "text/plain", "Not Found");
    });

    server.begin();

    Serial.println("GATEWAY BRIDGE READY");
    Serial.println("ESP-NOW ACK READY");

    Serial.print("WEB SSID: ");
    Serial.println(AP_SSID);

    Serial.print("WEB URL: http://");
    Serial.println(WiFi.softAPIP());

    printRelayState();
}

// ==================== LOOP ====================

void loop() {
    server.handleClient();
    checkSerialCommands();
    processEspNow();
    processFanStatuses();
    delay(2);
}
