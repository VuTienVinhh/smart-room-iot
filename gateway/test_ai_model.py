"""Offline test that DOES NOT change live telemetry, MQTT or actuators."""
import sys
from ai_engine import AIEngine

def main():
    ai = AIEngine()
    if not ai.ready:
        raise SystemExit('No model. Run: python gateway/train_ai.py')
    temp = float(sys.argv[1]) if len(sys.argv) >= 2 else 40.0
    hum = float(sys.argv[2]) if len(sys.argv) >= 3 else 90.0
    result = ai.inspect(temp, hum)
    print(f'Synthetic sample: {temp:.2f} C, {hum:.2f}% RH')
    print(f'IsolationForest score: {result["score"]:.5f} (lower = more unusual)')
    print(f'Learned threshold: {result["threshold"]:.5f}')
    print(f'Model classified as anomalous: {result["outlier"]}')
    print('TEST ONLY: no telemetry or alerts were sent to CoreIOT')

if __name__ == '__main__':
    main()
