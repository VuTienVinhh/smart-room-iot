# Smart Room IoT — LIGHT01

An ESP32-S3 smart room prototype with environmental monitoring, automatic and manual fan/lighting control, ESP-NOW communication, a Python gateway, CoreIOT integration, and experimental AI anomaly detection.

## 1. System architecture

```mermaid
flowchart LR
    D[DHT20] --> Y[YoloUNO ESP32-S3]
    L[LDR light sensor] --> Y
    Y --> F[Mini fan]
    Y --> R[4 RGB LEDs]
    Y <-->|ESP-NOW: telemetry, commands, ACK| W[Waveshare ESP32-S3 6CH]
    W <-->|Wi-Fi AP| P[Phone web UI]
    W <-->|USB serial| G[Python gateway]
    G <-->|HTTP| B[Local dashboard]
    G <-->|MQTT telemetry and RPC| C[CoreIOT]
    G --> A[Isolation Forest]
    G --> S[SQLite event history]
```

The Waveshare relay board acts as the ESP-NOW receiver, serial bridge and embedded web server. The relay terminals remain unloaded; legacy relay commands are retained for compatibility but the final web controls focus on the actual fan and LED modules. Do not connect mains electricity.

## 2. Hardware and wiring

Disconnect USB power before connecting modules. Use compatible 3.3 V Grove modules and keep the light sensor away from direct illumination by the controlled LED.

| Module | Board | Port | GPIO |
| --- | --- | --- | --- |
| DHT20 temperature/humidity | YoloUNO | I2C1 | SDA 11, SCL 12 |
| Mini fan module | YoloUNO | D3–D4 | 6, 7 |
| Four RGB LEDs | YoloUNO | D9–D10 | 18 (signal) |
| Analog LDR light sensor | YoloUNO | A0–A1 | 1 (signal) |
| YoloUNO USB | PC | COM13 on reference PC | — |
| Waveshare USB | PC | COM10 on reference PC | — |

COM numbers are examples from the reference laptop, not universal settings. The two boards communicate wirelessly on ESP-NOW channel 1.

## 3. Repository layout

```text
smart-room-iot/
  README.md
  .gitignore
  yolo_node/                  # Sensor and actuator firmware
  waveshare_bridge/           # ESP-NOW bridge and embedded web
  gateway/
    gateway_ai_ui.py          # Main gateway and local web server
    ai_engine.py              # AI inference and persistence logic
    n06_events.py             # Event history/audit interface
    train_ai.py               # Optional model training
    requirements_t09.txt      # AI + gateway dependencies
    requirements_t10.txt      # Gateway dependencies
    templates/                # Web interfaces
    models/room_anomaly.joblib
    data/t10_sensor_data.csv  # Training input snapshot
    test_ai_model.py
    test_three_consecutive.py
    test_alarm.py
  coreiot/                    # Exported cloud configurations
```

The `coreiot/` export filenames and contents should be checked against the actual files committed by the team. Build caches, local settings, backups, runtime CSV and SQLite files are excluded from Git.

## 4. Install on a new Windows laptop

Install Git, VS Code, the PlatformIO IDE extension, and Python. Open PowerShell and clone the repository using its actual HTTPS URL (replace `REPO_URL`):

```powershell
git clone REPO_URL
cd smart-room-iot
```

If LIGHT01 is still on the feature branch, use `git switch feature/smart-lighting` after cloning. After it is merged, use `main`.

Reference environment reported on 12 December 2026: Python 3.14.4 and scikit-learn 1.9.1. Previous firmware builds used Espressif32 6.13.0, DFRobot_DHT20 1.0.0 and Adafruit NeoPixel 1.15.5. The supplied PlatformIO configuration uses unpinned versions; inspect build output before changing versions. Exact full dependency versions should be captured from the working laptop in `gateway/requirements-lock.txt` if available.

Create an isolated environment without changing global Python packages:

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install --upgrade pip
```

If `gateway/requirements-lock.txt` is present, install it:

```powershell
.\.venv\Scripts\python.exe -m pip install -r .\gateway\requirements-lock.txt
```

Otherwise install the existing requirements and match the reported scikit-learn version:

```powershell
.\.venv\Scripts\python.exe -m pip install -r .\gateway\requirements_t09.txt "scikit-learn==1.9.1"
```

Use the working reference Python version if dependency installation fails. Only load the trusted model supplied by your team; joblib files can execute code when loaded. Cross-version model compatibility is not guaranteed. Verify the model loads and reports 841 baseline samples. Do not automatically retrain on the entire CSV: it may contain readings collected outside normal conditions.

## 5. Identify ports, build and flash

From the repository root:

```powershell
.\.venv\Scripts\python.exe -m serial.tools.list_ports -v
$pio = "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe"
& $pio --version
```

If the PlatformIO executable is not found, open PlatformIO in VS Code and finish its installation first. Unplug and reconnect one board at a time to identify its port. The example below uses COM10 for Waveshare and COM13 for YoloUNO. Replace them with the actual ports on your laptop.

Stop any serial monitors and the gateway before flashing. Build both firmware projects before uploading either:

```powershell
& $pio run -d .\waveshare_bridge
& $pio run -d .\yolo_node
.\.venv\Scripts\python.exe -m py_compile .\gateway\gateway_ai_ui.py
```

Only proceed if both builds report SUCCESS and Python compilation has no errors:

```powershell
& $pio run -d .\waveshare_bridge -t upload --upload-port COM10
& $pio run -d .\yolo_node -t upload --upload-port COM13
```

The explicit upload port overrides the reference `upload_port = COM10` setting in Waveshare's `platformio.ini`.

## 6. Start the system for each demo

No rebuild or upload is necessary on subsequent days unless firmware changes or a different board needs flashing. Connect both boards, check COM ports and start two terminals at the repository root.

**Terminal 1 — optional YoloUNO serial monitor**

```powershell
$pio = "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe"
& $pio device monitor --port COM13 --baud 115200
```

Expected messages include `DHT20 INIT SUCCESS`, `ACK SENDER READY`, `SMART ROOM FAN AUTO/MANUAL READY`, `SMART ROOM LIGHT AUTO/MANUAL READY`, `TX seq=...` and `ACK OK seq=...`.

**Terminal 2 — Python gateway**

```powershell
.\.venv\Scripts\python.exe .\gateway\gateway_ai_ui.py COM10
```

Enter the access token for your CoreIOT device when prompted. Never commit or share the token in logs. Expected messages include `MODEL READY: True BASELINE SAMPLES: 841`, `MQTT CONNECTED`, `TELEMETRY`, `FAN STATE` and `LIGHT STATE`.

| Interface | Address |
| --- | --- |
| Local PC dashboard | http://127.0.0.1:5000 |
| Phone embedded web | http://192.168.4.1 |
| CoreIOT cloud | https://app.coreiot.io |
| N06 event history | http://127.0.0.1:5000/n06/events |

For the phone, join the Waveshare Wi-Fi AP `SmartRoom_Local_ESP32` with the team-provided demo password. Stay connected even if the phone reports no Internet. Do not open a COM10 serial monitor while the Python gateway owns COM10. Stop running terminals with Ctrl+C.

## 7. Control logic

| Mode | Fan | Lighting |
| --- | --- | --- |
| AUTO | ON above 30 °C; OFF below 28 °C | ON at ADC ≤500; OFF at ADC ≥1500, after three consecutive qualifying readings |
| MANUAL ON | Force fan ON | Force LED ON |
| MANUAL OFF | Force fan OFF | Force LED OFF |

In the hysteresis band, retain the existing output state. The LED brightness is limited to 64/255. Ambient light is a relative 12-bit ADC measurement (0–4095); percentage = ADC / 4095 × 100, not calibrated lux. Thresholds are demo settings derived from cover/uncover tests outdoors and may require indoor calibration.

The controller reports mode separately from ON/OFF state. Confirmation represents the firmware-reported output state, not an independent electrical measurement. The local UI expires stale light state after 7 seconds and fan state after 15 seconds; cloud latest telemetry may retain old values, so check timestamps.

## 8. CoreIOT setup and restoration

1. Sign in and create or select a device named `SmartRoom_Gateway_01`; obtain its access token privately.
2. Import the exported temperature and lighting rule chains and dashboard from `coreiot/` using CoreIOT's import actions. Check the actual JSON filenames in the repository.
3. Rebind the dashboard entity aliases and RPC target to your device; imported IDs may refer to the original tenant.
4. In the root rule chain, retain Save Timeseries and the RPC handling path. Route Post telemetry to the temperature and lighting alarm chains. Rebind rule-chain references to imported chain IDs. Do not overwrite a working tenant root chain without backing it up.
5. Configure the notification rules/recipients for alarm creation and clearing separately if they were not exported. Use your own recipients and credentials.
6. Start the gateway and check Latest Telemetry for recent timestamps.

Expected keys: `temperature`, `humidity`, `seq`, `fan_mode`, `fan_on`, `light_raw`, `light_percent`, `light_mode`, `light_on`, `ai_status`, `ai_score`, `ai_anomaly`. Simulated AI tests publish separate `ai_test_*` keys.

Use the RPC debug terminal to test commands, one line at a time:

```text
setFan {"mode":"ON"}
setFan {"mode":"OFF"}
setFan {"mode":"AUTO"}
setLight {"mode":"ON"}
setLight {"mode":"OFF"}
setLight {"mode":"AUTO"}
getLight {}
```

For button widgets, use `setFan` or `setLight` as the RPC method and the corresponding JSON object as parameters. Use two-way RPC, a 10000 ms timeout and non-persistent requests. Verify success and the physical output. AUTO is a mode, not an unconditional ON state. Configure charts for temperature, humidity, `light_percent` and optionally `ai_score`; state widgets use mode and ON/OFF keys. Use an Active Alarms table with a suitable independent time window.

### Alarm logic

- `SmartRoom_HighTemperature`: create above 30 °C; clear below 28 °C.
- `SmartRoom_LightingWaste`: valid lighting telemetry only; create when MANUAL, light ON and ADC ≥3000; clear when light OFF, AUTO, or ADC ≤1500. This is a demonstration energy-use heuristic, not measured electricity consumption. It should not trigger on ordinary AUTO operation.
- Keep simulated AI inputs separate from physical temperature telemetry. They do not exercise the live temperature alarm.

Verify the imported chains match these conditions and the alarm types match between create/clear. Check actual notification behavior after import; exporting the dashboard alone does not transfer notification rules.

## 9. AI and data storage

Isolation Forest models normal temperature/humidity patterns only. Light sensing is rule-based and is not an AI input. The existing model reports 841 training samples and a threshold of approximately -0.69211; lower scores indicate more unusual observations. Three consecutive unusual LIVE readings trigger ANOMALY, and three normal readings recover NORMAL. This is an experimental novelty detector, not a calibrated safety or air-quality system.

- `gateway/data/t10_sensor_data.csv`: retained training input snapshot (5,088 rows were observed before the baseline commit; the model was trained earlier using 841 samples, not the entire current snapshot).
- `gateway/data/t10_live_sensor_data.csv`: new temperature/humidity runtime readings, excluded from Git.
- `gateway/data/ai_events.sqlite3`: local event database, excluded from Git; N06 supports filtering and CSV export.
- Local lighting history retains up to 180 reports in RAM. CoreIOT receives light telemetry for cloud history; local lighting history is not persistent SQLite storage.

Optional standalone tests from the repository root:

```powershell
.\.venv\Scripts\python.exe .\gateway\test_ai_model.py
.\.venv\Scripts\python.exe .\gateway\test_three_consecutive.py
```

The second test checks simulated persistence/recovery without replacing live readings. Do not retrain for a normal demo. If retraining is intentionally required, back up the existing model and select a verified normal-only dataset first.

## 10. Demo and regression checklist

| Test | Expected result |
| --- | --- |
| Start both boards and gateway | Live sensor readings, ACK, MQTT connected |
| Fan AUTO | Turns ON above 30 °C, OFF below 28 °C |
| Light AUTO | Cover sensor until three dark readings, LED ON; uncover until three bright readings, LED OFF |
| Manual overrides | Each actuator obeys ON/OFF and ignores sensor thresholds until AUTO selected |
| Simultaneous fan and light | Both work without resets or loss of telemetry |
| PC, phone, cloud | Commands change real hardware and state is reflected on the other interfaces |
| Ambient chart | Changes during cover/uncover test |
| Temperature alarm | Real T above 30 creates; below 28 clears |
| Lighting alarm | Bright + manual ON creates; OFF/AUTO clears |
| AI test buttons | 40 °C / 90% simulated input anomalous; trained-median sample normal; LIVE telemetry unchanged |
| N06 | LIVE/SIMULATED events identifiable; filters and CSV export work |
| Disconnect YoloUNO | State becomes stale/unknown locally; commands do not claim false success |
| Offline phone | Phone AP control works without cloud Internet |
| Restore connection | Telemetry and cloud control recover |

Reference LIGHT01 test evidence from 12 December 2026: first 50 sensor packets acknowledged, zero failures and zero retries; AUTO light transitions at ADC 275.8 and 4095; local and CoreIOT RPC confirmations observed; operator reported PC/phone/cloud controls working. The earlier FAN02 test recorded 700 successful packets, zero failures and eight retries. These are individual test runs, not guaranteed reliability. Repeat outstanding regression tests on the final hardware and save evidence. No formal grading result is claimed.

## 11. Troubleshooting

| Symptom | Action |
| --- | --- |
| COM port busy | Close any serial monitor or other gateway owning that port |
| No ESP-NOW ACK | Confirm both boards use matching LIGHT01 firmware and channel, reset if needed, inspect serial logs |
| Browser connection refused | Start `gateway_ai_ui.py`, verify port 5000 and use localhost on the gateway PC |
| Phone cannot reach web | Join the board AP, use 192.168.4.1, stay connected without Internet |
| MQTT not connected | Verify Internet and correct device token; do not print token |
| RPC timeout | Verify fresh device state, gateway serial ownership, correct method/params and device alias |
| AI model load error | Check Python and exact training/runtime dependency compatibility; restore trusted model rather than blindly retraining |
| ADC 4095 outdoors | ADC saturation; cover/uncover to verify response, calibrate indoors as required |
| LED/fan causes reset | Stop testing; check cables and USB power capacity; avoid direct sunlight and overheating |
| Cloud state stale | Check latest telemetry timestamps and gateway connection |

## 12. Git and safety

Stable FAN02 baseline: `eddf153`, tag `v1.0.0-fan-stable`. LIGHT01 adds lighting and updated monitoring on the `feature/smart-lighting` branch before merging to `main`. To roll back, preserve local work first, use the stable source, rebuild and reflash both boards and start the matching gateway. Changing Git branches alone does not change firmware already flashed.

Keep access tokens, personal passwords, private recipient information, runtime data, database files and backups out of commits. Review CoreIOT JSON before sharing. ESP-NOW broadcast and MQTT over port 1883 are demo transports, not production security. Use trusted networks, do not expose the Flask development server to the Internet, and leave relay terminals unloaded.
