
from unittest.mock import patch
from ai_engine import AIEngine

engine = AIEngine(persistence=3)

if not engine.ready:
    raise RuntimeError("AI model not found")

anomaly = (40.0, 90.0)
baseline = tuple(float(v) for v in engine.baseline)

print("SIMULATED PERSISTENCE TEST")
print("Threshold:", engine.threshold)

assert engine.inspect(*anomaly)["outlier"], (
    "40C/90% was not classified as anomalous"
)
assert not engine.inspect(*baseline)["outlier"], (
    "Baseline was classified as anomalous"
)

events = []

def fake_write_event(kind, source, temp, hum, score, message):
    event = {
        "kind": kind,
        "source": "SIMULATED",
        "temperature": temp,
        "humidity": hum
    }
    events.append(event)
    return event

with patch("ai_engine.write_event",
           side_effect=fake_write_event):

    print("\n=== THREE ANOMALY READINGS ===")

    for i in range(1, 4):
        result, event = engine.update(*anomaly)
        print(
            f"Reading {i}: "
            f"status={result['status']}, "
            f"event={event['kind'] if event else 'None'}"
        )

    assert engine.active
    assert events[-1]["kind"] == "AI_ANOMALY"

    print("\n=== THREE NORMAL READINGS ===")

    for i in range(1, 4):
        result, event = engine.update(*baseline)
        print(
            f"Reading {i}: "
            f"status={result['status']}, "
            f"event={event['kind'] if event else 'None'}"
        )

    assert not engine.active
    assert events[-1]["kind"] == "AI_RECOVERED"

print("\nTEST PASSED")
print("No real telemetry or event history was modified.")
