
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <esp_now.h>
#include <esp_wifi.h>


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
QueueHandle_t lightStatusQueue = nullptr;
uint32_t lightNextRequestId = 1;
FanStatusPacket latestFan = {}, confirmedFan = {};
LightStatusPacket latestLight = {}, confirmedLight = {};
bool fanReceived = false, lightReceived = false;
uint32_t lastFanMs = 0, lastLightMs = 0;
void processEspNow();
void processFanStatuses();
void processLightStatuses();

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
<h2>Cooling Fan</h2><div id="fan">Waiting...</div>
<button class="on" onclick="command('fan','auto')">AUTO</button>
<button class="on" onclick="command('fan','on')">MANUAL ON</button>
<button class="off" onclick="command('fan','off')">MANUAL OFF</button>
</div>
<div class="card control">
<h2>Room Lighting</h2><div id="light">Waiting...</div><p id="ambient">--</p>
<button class="on" onclick="command('light','auto')">AUTO</button>
<button class="on" onclick="command('light','on')">MANUAL ON</button>
<button class="off" onclick="command('light','off')">MANUAL OFF</button>
<p>ADC 0–4095; AUTO ON ≤500, OFF ≥1500 (3 readings).</p>
</div><p id="notice" role="status"></p><p id="connection">Connecting...</p></div>
<script>
const el=id=>document.getElementById(id);
let busy=false;
async function refreshData(){
 try{
  const r=await fetch('/api/status',{cache:'no-store'});if(!r.ok)throw Error('HTTP error');
  const d=await r.json();
  el('temp').textContent=d.sensor_online?d.temperature.toFixed(2)+' C':'--';
  el('hum').textContent=d.sensor_online?d.humidity.toFixed(2)+' %':'--';
  for(const name of ['fan','light'])el(name).textContent=d[name+'_online']?d[name+'_mode']+' / '+(d[name+'_on']?'ON':'OFF'):'UNKNOWN / OFFLINE';
  el('ambient').textContent=d.light_online?'Ambient light: '+d.light_raw.toFixed(1)+' ADC ('+d.light_percent.toFixed(1)+'% ADC range)':'Light sensor offline';
  el('connection').textContent=d.sensor_online?'Sensor online | seq='+d.seq:'Waiting for sensor data';
 }catch(e){el('connection').textContent='Web server disconnected';el('fan').textContent=el('light').textContent='UNKNOWN';}
}
async function command(device,mode){
 if(busy)return;busy=true;document.querySelectorAll('button').forEach(b=>b.disabled=true);
 el('notice').textContent='Waiting for YoloUNO confirmation...';
 try{const r=await fetch('/api/'+device+'/'+mode,{method:'POST'});const d=await r.json();if(!r.ok||!d.success)throw Error(d.error||'Command failed');el('notice').textContent=device+' confirmed: '+d.mode+' / '+(d.on?'ON':'OFF');}
 catch(e){el('notice').textContent='Error: '+e.message;}
 finally{busy=false;document.querySelectorAll('button').forEach(b=>b.disabled=false);refreshData();}
}
refreshData();setInterval(()=>{if(!busy)refreshData();},2000);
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

    json += ",\"fan_online\":"; json += (fanReceived && millis()-lastFanMs < 15000) ? "true" : "false";
    json += ",\"fan_mode\":\""; json += latestFan.mode == 0 ? "AUTO" : "MANUAL"; json += "\"";
    json += ",\"fan_on\":"; json += latestFan.on ? "true" : "false";
    json += ",\"light_online\":"; json += (lightReceived && millis()-lastLightMs < 7000) ? "true" : "false";
    json += ",\"light_mode\":\""; json += latestLight.mode == 0 ? "AUTO" : "MANUAL"; json += "\"";
    json += ",\"light_on\":"; json += latestLight.on ? "true" : "false";
    json += ",\"light_raw\":"; json += String(latestLight.raw, 1);
    json += ",\"light_percent\":"; json += String(latestLight.raw * 100.0f / 4095.0f, 2);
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

uint32_t queueActuator(bool light, uint8_t command) {
    if (!yoloKnown || !esp_now_is_peer_exist(lastYoloMac)) return 0;
    uint32_t &next = light ? lightNextRequestId : fanNextRequestId;
    uint32_t id = next++;
    if (!id) id = next++;
    FanCommandPacket packet = {};
    packet.magic = light ? LIGHT_COMMAND_MAGIC : FAN_COMMAND_MAGIC;
    packet.request_id = id;
    packet.command = command;
    return esp_now_send(lastYoloMac, reinterpret_cast<uint8_t*>(&packet), sizeof(packet)) == ESP_OK ? id : 0;
}
void sendActuatorCommand(const String &cmd, bool light) {
    String mode = cmd.substring(light ? 6 : 4);
    uint8_t command = mode == "AUTO" ? 0 : mode == "ON" ? 1 : mode == "OFF" ? 2 : mode == "STATUS" ? 3 : 255;
    uint32_t id = command <= 3 ? queueActuator(light, command) : 0;
    if (!id) Serial.printf("{\"%s_error\":\"send_failed_or_invalid_command\"}\n", light ? "light" : "fan");
    else Serial.printf("%s TX QUEUED request=%lu command=%u\n", light ? "LIGHT" : "FAN", (unsigned long)id, command);
}
// HTTP commands wait for matching firmware confirmation while servicing ESP-NOW.
// Only serial-originated commands emit TX QUEUED lines for the PC gateway.
void handleActuator(bool light, uint8_t command) {
    uint32_t id = queueActuator(light, command);
    if (!id) {server.send(503,"application/json","{\"success\":false,\"error\":\"YoloUNO unavailable\"}");return;}
    uint32_t start = millis();
    while (millis()-start < 1800) {
        processEspNow(); processFanStatuses(); processLightStatuses();
        uint32_t receivedId = light ? confirmedLight.request_id : confirmedFan.request_id;
        if (receivedId == id) {
            uint8_t mode = light ? confirmedLight.mode : confirmedFan.mode;
            bool on = light ? confirmedLight.on : confirmedFan.on;
            bool ok = command == 0 ? mode == 0 : mode == 1 && on == (command == 1);
            String json = "{\"success\":"; json += ok ? "true" : "false";
            json += ",\"mode\":\"";json += mode==0?"AUTO":"MANUAL";json += "\",\"on\":";json += on?"true":"false";json += "}";
            server.send(ok?200:502,"application/json",json);return;
        }
        delay(2);
    }
    server.send(504,"application/json","{\"success\":false,\"error\":\"No matching confirmation\"}");
}

void processFanStatuses() {
    FanStatusPacket status = {};
    while (xQueueReceive(fanStatusQueue, &status, 0) == pdTRUE) {
        latestFan = status;
        if (status.request_id) confirmedFan = status;
        fanReceived = true;
        lastFanMs = millis();
        Serial.printf("{\"fan_mode\":\"%s\",\"fan_on\":%s,\"fan_request_id\":%lu}\n",
                     status.mode == 0 ? "AUTO" : "MANUAL",
                     status.on ? "true" : "false", (unsigned long)status.request_id);
    }
}

void processLightStatuses() {
    LightStatusPacket status = {};
    while (xQueueReceive(lightStatusQueue, &status, 0) == pdTRUE) {
        if (!(status.raw >= 0 && status.raw <= 4095) || status.mode > 1 || status.on > 1) continue;
        latestLight = status;
        if (status.request_id) confirmedLight = status;
        lightReceived = true; lastLightMs = millis();
        Serial.printf("{\"light_mode\":\"%s\",\"light_on\":%s,\"light_raw\":%.1f,\"light_percent\":%.2f,\"light_request_id\":%lu}\n",
            status.mode == 0 ? "AUTO" : "MANUAL", status.on ? "true" : "false", status.raw,
            status.raw * 100.0f / 4095.0f, (unsigned long)status.request_id);
    }
}
void processCommand(String cmd) {
    cmd.trim();
    cmd.toUpperCase();

    if (cmd.startsWith("FAN ")) {
        sendActuatorCommand(cmd, false);
        return;
    }
    if (cmd.startsWith("LIGHT ")) {
        sendActuatorCommand(cmd, true); return;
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

    if (len == sizeof(LightStatusPacket)) {
        LightStatusPacket status = {};
        memcpy(&status, data, sizeof(status));
        if (status.magic == LIGHT_STATUS_MAGIC && lightStatusQueue) xQueueSend(lightStatusQueue, &status, 0);
        return;
    }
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

    lightStatusQueue = xQueueCreate(12, sizeof(LightStatusPacket));
    if (rxQueue == nullptr || fanStatusQueue == nullptr || lightStatusQueue == nullptr) {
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

    server.on("/api/fan/auto", HTTP_POST, [](){handleActuator(false,0);});
    server.on("/api/fan/on", HTTP_POST, [](){handleActuator(false,1);});
    server.on("/api/fan/off", HTTP_POST, [](){handleActuator(false,2);});
    server.on("/api/light/auto", HTTP_POST, [](){handleActuator(true,0);});
    server.on("/api/light/on", HTTP_POST, [](){handleActuator(true,1);});
    server.on("/api/light/off", HTTP_POST, [](){handleActuator(true,2);});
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
    processLightStatuses();
    delay(2);
}
