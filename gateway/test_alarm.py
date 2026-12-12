
import sys
import json
import threading
from getpass import getpass

import paho.mqtt.client as mqtt

if len(sys.argv) != 2:
    print("Usage: python gateway/test_alarm.py 31.5")
    sys.exit(1)

temperature = float(sys.argv[1])
token = getpass("CoreIOT Access Token: ").strip()

connected = threading.Event()

def on_connect(client, userdata, flags, reason_code, properties):
    if reason_code == 0:
        connected.set()
        print("[MQTT] CONNECTED")
    else:
        print("[MQTT] CONNECT ERROR:", reason_code)

client = mqtt.Client(
    callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
    protocol=mqtt.MQTTv311
)

client.username_pw_set(token)
client.on_connect = on_connect

try:
    client.connect("app.coreiot.io", 1883, 60)
    client.loop_start()

    if not connected.wait(10):
        raise RuntimeError("MQTT connection failed")

    payload = {
        "temperature": temperature,
        "humidity": 52.0,
        "test_mode": True
    }

    result = client.publish(
        "v1/devices/me/telemetry",
        json.dumps(payload),
        qos=1
    )

    result.wait_for_publish(timeout=10)

    if not result.is_published():
        raise RuntimeError("Publish not confirmed")

    print("[TEST TELEMETRY]", payload)
    print("[MQTT] PUBLISHED")

finally:
    client.disconnect()
    client.loop_stop()
