"""Smart Room T10: PC-local Web UI + ESP-NOW bridge + CoreIOT MQTT/RPC.

Run: python gateway/gateway_ai_ui.py COM10
One process owns the serial port. Keep previous gateway scripts stopped.
"""

import csv
import json
import os
import queue
import re
import sys
import threading
import time
from collections import deque
from dataclasses import dataclass, field
from datetime import datetime
from getpass import getpass
from pathlib import Path

import paho.mqtt.client as mqtt
import serial
from flask import Flask, jsonify, render_template, request
from ai_engine import AIEngine, recent_events, write_event
from n06_events import events_blueprint

MQTT_HOST = "app.coreiot.io"
MQTT_PORT = 1883
MQTT_TELEMETRY = "v1/devices/me/telemetry"
MQTT_ATTRIBUTES = "v1/devices/me/attributes"
RPC_SUB = "v1/devices/me/rpc/request/+"
RPC_RESPONSE = "v1/devices/me/rpc/response/"
BAUD = 115200

# This matches the tested Waveshare firmware. Do not change it unnecessarily.
RX_RE = re.compile(r"^RX seq=(\d+) temp=(-?\d+(?:\.\d+)?) hum=(-?\d+(?:\.\d+)?)$")
app = Flask(__name__)
app.register_blueprint(events_blueprint)
ai_engine = AIEngine()
state_lock = threading.Lock()
state = {
    "seq": None,
    "temperature": None,
    "humidity": None,
    "relay_ch1": None,
    "fan_mode": None,
    "fan_on": None,
    "light_mode": None,
    "light_on": None,
    "light_raw": None,
    "light_percent": None,
    "last_light_monotonic": None,
    "last_fan_monotonic": None,
    "last_timestamp": None,
    "last_monotonic": None,
    "received": 0,
    "error": None,
    "ai_status": "NO_MODEL",
    "ai_score": None,
    "ai_anomaly": False,
}
history = deque(maxlen=180)
light_history = deque(maxlen=180)
command_queue = queue.Queue(maxsize=20)
mqtt_online = threading.Event()
mqtt_client = None


@dataclass
class Command:
    command: str
    target: object = None
    rpc_id: str = None
    deadline: float = 0.0
    done: threading.Event = field(default_factory=threading.Event)
    reply: object = None
    fan_request_id: int = None
    light_request_id: int = None


def parse_state(value):
    if type(value) is bool:
        return value
    if type(value) is int and value in (0, 1):
        return bool(value)
    if isinstance(value, dict):
        if "state" in value:
            return parse_state(value["state"])
        if "value" in value:
            return parse_state(value["value"])
    return None


def publish_json(topic, payload):
    if not mqtt_online.is_set() or mqtt_client is None:
        return False
    result = mqtt_client.publish(topic, json.dumps(payload), qos=1)
    return result.rc == mqtt.MQTT_ERR_SUCCESS


def rpc_reply(rpc_id, payload):
    if rpc_id is not None:
        publish_json(RPC_RESPONSE + rpc_id, payload)
        print("[RPC RESPONSE]", payload, flush=True)


def enqueue(command):
    try:
        command.deadline = time.monotonic() + 6
        command_queue.put_nowait(command)
        return True
    except queue.Full:
        return False


def on_connect(client, userdata, flags, reason_code, properties):
    if reason_code == 0:
        mqtt_online.set()
        client.subscribe(RPC_SUB, qos=1)
        print("[MQTT] CONNECTED, RPC subscribed", flush=True)
    else:
        mqtt_online.clear()
        print("[MQTT] connection refused:", reason_code, flush=True)


def on_disconnect(client, userdata, disconnect_flags, reason_code, properties):
    mqtt_online.clear()
    print("[MQTT] DISCONNECTED:", reason_code, flush=True)


def on_message(client, userdata, message):
    if not message.topic.startswith("v1/devices/me/rpc/request/"):
        return
    rpc_id = message.topic.rsplit("/", 1)[-1]
    try:
        data = json.loads(message.payload.decode("utf-8"))
        method = data.get("method")
        params = data.get("params")
    except (UnicodeDecodeError, ValueError, AttributeError):
        rpc_reply(rpc_id, {"success": False, "error": "Invalid RPC JSON"})
        return

    if method == "setRelay":
        target = parse_state(params)
        if target is None:
            rpc_reply(rpc_id, {"success": False, "error": "Invalid relay parameter"})
            return
        cmd = Command("ON" if target else "OFF", target=target, rpc_id=rpc_id)
    elif method == "getRelay":
        cmd = Command("STATUS", rpc_id=rpc_id)
    elif method == "setFan":
        value = params.get("mode") if isinstance(params, dict) else params
        mode = value.upper() if isinstance(value, str) else None
        if mode not in ("AUTO", "ON", "OFF"):
            rpc_reply(rpc_id, {"success": False, "error": "Use AUTO, ON or OFF"})
            return
        cmd = Command("FAN " + mode, target=mode, rpc_id=rpc_id)
    elif method == "getFan":
        cmd = Command("FAN STATUS", rpc_id=rpc_id)
    elif method == "setLight":
        value = params.get("mode") if isinstance(params, dict) else params
        mode = value.upper() if isinstance(value, str) else None
        if mode not in ("AUTO", "ON", "OFF"):
            rpc_reply(rpc_id, {"success": False, "error": "Use AUTO, ON or OFF"})
            return
        cmd = Command("LIGHT " + mode, target=mode, rpc_id=rpc_id)
    elif method == "getLight":
        cmd = Command("LIGHT STATUS", rpc_id=rpc_id)
    else:
        rpc_reply(rpc_id, {"success": False, "error": "Unknown method"})
        return
    if not enqueue(cmd):
        rpc_reply(rpc_id, {"success": False, "error": "Gateway busy"})
    else:
        print("[RPC RECEIVED]", method, params, flush=True)


@app.get("/")
def dashboard():
    return render_template("ai_dashboard.html")


@app.get("/api/state")
def get_state():
    with state_lock:
        result = dict(state)
    last = result.pop("last_monotonic")
    last_light = result.pop("last_light_monotonic")
    last_fan = result.pop("last_fan_monotonic")
    result["light_online"] = last_light is not None and time.monotonic() - last_light < 7
    result["fan_online"] = last_fan is not None and time.monotonic() - last_fan < 15
    result["sensor_online"] = last is not None and time.monotonic() - last < 10
    result["mqtt_online"] = mqtt_online.is_set()
    result["ai_model_samples"] = ai_engine.samples
    result["ai_baseline_temp"] = ai_engine.baseline[0] if ai_engine.baseline else None
    result["ai_baseline_hum"] = ai_engine.baseline[1] if ai_engine.baseline else None
    return jsonify(result)


@app.get("/api/history")
def get_history():
    with state_lock:
        points = list(history)
    return jsonify(points)


@app.post("/api/relay")
def control_relay():
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict) or type(payload.get("state")) is not bool:
        return jsonify({"success": False, "error": "Expected Boolean state"}), 400
    target = payload["state"]
    cmd = Command("ON" if target else "OFF", target=target)
    if not enqueue(cmd):
        return jsonify({"success": False, "error": "Gateway command queue full"}), 503
    if not cmd.done.wait(timeout=6):
        return jsonify({"success": False, "error": "Board response timed out"}), 504
    return jsonify(cmd.reply), 200 if cmd.reply.get("success") else 502


# FAN02 MANUAL CONTROL (separate from the Waveshare relay).
@app.post("/api/fan")
def control_fan():
    data = request.get_json(silent=True)
    mode = data.get("mode") if isinstance(data, dict) else None
    if mode not in ("AUTO", "ON", "OFF"):
        return jsonify({"success": False, "error": "Expected AUTO, ON or OFF"}), 400
    cmd = Command("FAN " + mode, target=mode)
    if not enqueue(cmd):
        return jsonify({"success": False, "error": "Gateway busy"}), 503
    if not cmd.done.wait(timeout=7):
        return jsonify({"success": False, "error": "No fan confirmation from YoloUNO"}), 504
    return jsonify(cmd.reply), 200 if cmd.reply.get("success") else 502


@app.get("/api/light/history")
def get_light_history():
    with state_lock:
        return jsonify(list(light_history))


@app.post("/api/light")
def control_light():
    data = request.get_json(silent=True)
    mode = data.get("mode") if isinstance(data, dict) else None
    if mode not in ("AUTO", "ON", "OFF"):
        return jsonify({"success": False, "error": "Expected AUTO, ON or OFF"}), 400
    cmd = Command("LIGHT " + mode, target=mode)
    if not enqueue(cmd):
        return jsonify({"success": False, "error": "Gateway busy"}), 503
    if not cmd.done.wait(timeout=7):
        return jsonify({"success": False, "error": "No light confirmation from YoloUNO"}), 504
    return jsonify(cmd.reply), 200 if cmd.reply.get("success") else 502


@app.get("/api/ai/events")
def ai_events():
    return jsonify(recent_events(30))


@app.post("/api/ai/test")
def test_ai():
    # Explicit SIMULATION. Never changes actual sensor readings or relay state.
    data = request.get_json(silent=True)
    if not isinstance(data, dict):
        return jsonify({"error": "Provide temperature and humidity"}), 400
    try:
        temp = float(data["temperature"])
        hum = float(data["humidity"])
    except (ValueError, TypeError, KeyError):
        return jsonify({"error": "Invalid numeric sample"}), 400
    if not (-20 <= temp <= 80 and 0 <= hum <= 100):
        return jsonify({"error": "Out of supported test range"}), 400
    prediction = ai_engine.inspect(temp, hum)
    if prediction is None:
        return jsonify({"error": "Train model first and restart AI Gateway"}), 503
    kind = "AI_TEST_ANOMALY" if prediction["outlier"] else "AI_TEST_NORMAL"
    event = write_event(kind, "SIMULATED", temp, hum, prediction["score"],
                        "Simulated test sample; not a physical DHT20 reading")
    queued = publish_json(MQTT_TELEMETRY, {
        "ai_test_anomaly": prediction["outlier"],
        "ai_test_score": prediction["score"],
        "ai_test_event_id": event["id"],
        "ai_test_timestamp": event["timestamp"],
    })
    print("[AI TEST]", event, "MQTT_QUEUED=" + str(queued), flush=True)
    return jsonify({"prediction": prediction, "event": event,
                    "mqtt_queued": queued})


def run_http():
    # Loopback only: this UI can command physical relay outputs.
    app.run(host="127.0.0.1", port=5000, threaded=True,
            debug=False, use_reloader=False)


def handle_board_line(line, writer, csv_file, pending):
    match = RX_RE.fullmatch(line)
    if match:
        seq = int(match.group(1))
        temperature = float(match.group(2))
        humidity = float(match.group(3))
        timestamp = datetime.now().astimezone().isoformat(timespec="seconds")
        prediction, event = ai_engine.update(temperature, humidity)
        with state_lock:
            state.update(seq=seq, temperature=temperature, humidity=humidity,
                         received=state["received"] + 1,
                         ai_status=prediction["status"],
                         ai_score=prediction["score"],
                         ai_anomaly=prediction["active"],
                         last_timestamp=timestamp, last_monotonic=time.monotonic())
            history.append({"seq": seq, "timestamp": timestamp,
                            "temperature": temperature, "humidity": humidity})
        writer.writerow([timestamp, "room_sensor_01", seq, temperature, humidity])
        csv_file.flush()
        payload = {"seq": seq, "temperature": temperature, "humidity": humidity}
        if ai_engine.ready:
            payload.update(ai_score=prediction["score"],
                           ai_anomaly=prediction["active"],
                           ai_status=prediction["status"])
        publish_json(MQTT_TELEMETRY, payload)
        if event is not None:
            queued = publish_json(MQTT_TELEMETRY, {
                "ai_event_type": event["kind"],
                "ai_event_id": event["id"],
                "ai_event_timestamp": event["timestamp"],
                "ai_event_message": event["message"],
            })
            print("[AI EVENT]", event["kind"],
                  "MQTT_QUEUED=" + str(queued), flush=True)
        print(f"[TELEMETRY] seq={seq} temp={temperature:.2f} hum={humidity:.2f}",
              flush=True)
        return pending

    if line.startswith("{"):
        try:
            board_msg = json.loads(line)
        except ValueError:
            return pending
        relay = board_msg.get("relay_ch1")
        if type(relay) is bool:
            with state_lock:
                state["relay_ch1"] = relay
            publish_json(MQTT_TELEMETRY, {"relay_ch1": relay})
            publish_json(MQTT_ATTRIBUTES, {"relay_ch1": relay})
            print("[RELAY STATE]", "ON" if relay else "OFF", flush=True)
            if pending is not None and pending.command in ("ON", "OFF", "STATUS"):
                success = pending.target is None or pending.target == relay
                reply = {"success": success, "relay_ch1": relay}
                pending.reply = reply
                pending.done.set()
                rpc_reply(pending.rpc_id, reply)
                return None
        fan_mode = board_msg.get("fan_mode")
        fan_on = board_msg.get("fan_on")
        if fan_mode in ("AUTO", "MANUAL") and type(fan_on) is bool:
            with state_lock:
                state["fan_mode"] = fan_mode
                state["fan_on"] = fan_on
                state["last_fan_monotonic"] = time.monotonic()
            publish_json(MQTT_TELEMETRY, {"fan_mode": fan_mode, "fan_on": fan_on})
            publish_json(MQTT_ATTRIBUTES, {"fan_mode": fan_mode, "fan_on": fan_on})
            print("[FAN STATE]", fan_mode, "ON" if fan_on else "OFF", flush=True)
            if pending is not None and pending.command.startswith("FAN "):
                req_id = board_msg.get("fan_request_id")
                # Request id == 0 indicates an unsolicited periodic state.
                if type(req_id) is int and req_id > 0 and req_id == pending.fan_request_id:
                    success = (pending.command == "FAN STATUS" or
                               (pending.target == "AUTO" and fan_mode == "AUTO") or
                               (pending.target == "ON" and fan_mode == "MANUAL" and fan_on) or
                               (pending.target == "OFF" and fan_mode == "MANUAL" and not fan_on))
                    reply = {"success": bool(success), "fan_mode": fan_mode,
                             "fan_on": fan_on}
                    pending.reply = reply
                    pending.done.set()
                    rpc_reply(pending.rpc_id, reply)
                    return None
        light_mode = board_msg.get("light_mode")
        light_on = board_msg.get("light_on")
        light_raw = board_msg.get("light_raw")
        if (light_mode in ("AUTO", "MANUAL") and type(light_on) is bool and
                type(light_raw) in (int, float) and 0 <= light_raw <= 4095):
            light_percent = round(light_raw * 100 / 4095, 2)
            payload = {"light_mode": light_mode, "light_on": light_on,
                       "light_raw": light_raw, "light_percent": light_percent}
            with state_lock:
                state.update(payload, last_light_monotonic=time.monotonic())
                light_history.append({"timestamp": datetime.now().astimezone().isoformat(timespec="seconds"),
                                      "light_raw": light_raw, "light_percent": light_percent})
            publish_json(MQTT_TELEMETRY, payload)
            publish_json(MQTT_ATTRIBUTES, {"light_mode": light_mode, "light_on": light_on})
            print("[LIGHT STATE]", light_mode, "ON" if light_on else "OFF", "ADC:", light_raw, flush=True)
            if pending is not None and pending.command.startswith("LIGHT "):
                req_id = board_msg.get("light_request_id")
                if type(req_id) is int and req_id > 0 and req_id == pending.light_request_id:
                    success = (pending.command == "LIGHT STATUS" or
                               (pending.target == "AUTO" and light_mode == "AUTO") or
                               (pending.target == "ON" and light_mode == "MANUAL" and light_on) or
                               (pending.target == "OFF" and light_mode == "MANUAL" and not light_on))
                    reply = {"success": bool(success), **payload}
                    pending.reply = reply
                    pending.done.set()
                    rpc_reply(pending.rpc_id, reply)
                    return None
        light_error = board_msg.get("light_error")
        if light_error and pending is not None and pending.command.startswith("LIGHT "):
            reply = {"success": False, "error": str(light_error)}
            pending.reply = reply
            pending.done.set()
            rpc_reply(pending.rpc_id, reply)
            return None
        fan_error = board_msg.get("fan_error")
        if fan_error and pending is not None and pending.command.startswith("FAN "):
            reply = {"success": False, "error": str(fan_error)}
            pending.reply = reply
            pending.done.set()
            rpc_reply(pending.rpc_id, reply)
            return None
    elif line.startswith("FAN TX QUEUED request="):
        match = re.match(r"^FAN TX QUEUED request=(\d+) command=\d+$", line)
        if match and pending is not None and pending.command.startswith("FAN "):
            pending.fan_request_id = int(match.group(1))
    elif line.startswith("LIGHT TX QUEUED request="):
        match = re.match(r"^LIGHT TX QUEUED request=(\d+) command=\d+$", line)
        if match and pending is not None and pending.command.startswith("LIGHT "):
            pending.light_request_id = int(match.group(1))
    elif "ERROR" in line or "READY" in line:
        print("[BOARD]", line, flush=True)
    return pending


def main():
    global mqtt_client
    serial_port = sys.argv[1] if len(sys.argv) > 1 else "COM10"
    token = os.getenv("COREIOT_DEVICE_TOKEN", "").strip()
    if not token:
        token = getpass("CoreIOT device access token (hidden): ").strip()
    if not token:
        print("Missing CoreIOT device token")
        return

    mqtt_client = mqtt.Client(
        callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
        protocol=mqtt.MQTTv311)
    mqtt_client.username_pw_set(token)
    mqtt_client.on_connect = on_connect
    mqtt_client.on_disconnect = on_disconnect
    mqtt_client.on_message = on_message

    csv_dir = Path(__file__).resolve().parent / "data"
    csv_dir.mkdir(parents=True, exist_ok=True)
    csv_path = csv_dir / "t10_live_sensor_data.csv"
    write_header = not csv_path.exists() or csv_path.stat().st_size == 0

    try:
        # A single process is the only owner of COM10.
        with serial.Serial(serial_port, BAUD, timeout=0.1, write_timeout=2) as ser:
            print("[SERIAL] OPEN", serial_port, flush=True)
            print("[AI] MODEL READY: " + str(ai_engine.ready),
                  "BASELINE SAMPLES:", ai_engine.samples, flush=True)
            mqtt_client.connect_async(MQTT_HOST, MQTT_PORT, 60)
            mqtt_client.loop_start()
            threading.Thread(target=run_http, daemon=True).start()
            print("[WEB] Open http://127.0.0.1:5000", flush=True)
            ser.write(b"STATUS\n")
            # FAN/LIGHT periodic firmware reports initialize state; no untracked requests.
            pending = None
            with csv_path.open("a", newline="", encoding="utf-8") as csv_file:
                writer = csv.writer(csv_file)
                if write_header:
                    writer.writerow(["timestamp", "node_id", "seq", "temperature", "humidity"])
                    csv_file.flush()
                while True:
                    # All COM10 reads/writes happen in this thread.
                    if pending is None:
                        try:
                            cmd = command_queue.get_nowait()
                        except queue.Empty:
                            pass
                        else:
                            if time.monotonic() >= cmd.deadline:
                                cmd.reply = {"success": False, "error": "Command expired in queue"}
                                cmd.done.set()
                                rpc_reply(cmd.rpc_id, cmd.reply)
                                continue
                            try:
                                ser.write((cmd.command + "\n").encode("utf-8"))
                                ser.flush()
                                cmd.deadline = min(cmd.deadline, time.monotonic() + 4)
                                pending = cmd
                                print("[SERIAL COMMAND]", cmd.command, flush=True)
                            except serial.SerialException as exc:
                                cmd.reply = {"success": False, "error": str(exc)}
                                cmd.done.set()
                                rpc_reply(cmd.rpc_id, cmd.reply)
                    raw = ser.readline().decode("utf-8", errors="replace").strip()
                    if raw:
                        pending = handle_board_line(raw, writer, csv_file, pending)
                    if pending is not None and time.monotonic() > pending.deadline:
                        pending.reply = {"success": False, "error": "Device response timeout"}
                        pending.done.set()
                        rpc_reply(pending.rpc_id, pending.reply)
                        print("[SERIAL] DEVICE TIMEOUT", flush=True)
                        pending = None
    except KeyboardInterrupt:
        print("\n[GATEWAY] Stopped")
    except (serial.SerialException, OSError) as exc:
        print("[ERROR]", exc)
    finally:
        mqtt_client.disconnect()
        mqtt_client.loop_stop()


if __name__ == "__main__":
    main()
