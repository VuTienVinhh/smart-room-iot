"""Train a NORMAL-baseline IsolationForest on real readings saved by T10.

Run from the project root:
 python gateway/train_ai.py

Re-train deliberately only after verifying the CSV represents normal operation.
"""
import csv
from datetime import datetime
from pathlib import Path
import sys
import joblib
import numpy as np
from sklearn.ensemble import IsolationForest

ROOT = Path(__file__).resolve().parent
DATA = ROOT / 'data' / 't10_sensor_data.csv'
MODEL = ROOT / 'models' / 'room_anomaly.joblib'
MIN_SAMPLES = 100


def main():
    if not DATA.exists():
        raise SystemExit('CSV not found: ' + str(DATA))
    samples = []
    with DATA.open(encoding='utf-8-sig', newline='') as f:
        reader = csv.DictReader(f)
        for row in reader:
            try:
                temp = float(row['temperature'])
                hum = float(row['humidity'])
                if not (np.isfinite(temp) and np.isfinite(hum)):
                    continue
                if not (0 <= temp <= 55 and 0 <= hum <= 100):
                    continue
                samples.append([temp, hum])
            except (ValueError, TypeError, KeyError):
                continue
    if len(samples) < MIN_SAMPLES:
        raise SystemExit(f'Need >= {MIN_SAMPLES} real normal readings, found {len(samples)}. Keep T10 collecting before training.')

    X = np.asarray(samples, dtype=float)
    print(f'Loaded {len(X)} samples from {DATA}')
    print(f'Temperature range: {X[:,0].min():.2f} to {X[:,0].max():.2f} C')
    print(f'Humidity range: {X[:,1].min():.2f} to {X[:,1].max():.2f} %')
    answer = input('Does this CSV represent NORMAL room conditions? Type YES: ')
    if answer != 'YES':
        raise SystemExit('Training cancelled. Inspect/clean the CSV first.')

    model = IsolationForest(n_estimators=150, max_samples='auto',
                            contamination='auto', random_state=42, n_jobs=-1)
    model.fit(X)
    scores = model.score_samples(X)
    # Inlier-only training data; 1st percentile sets an exploratory novelty boundary.
    threshold = float(np.percentile(scores, 1.0))

    MODEL.parent.mkdir(parents=True, exist_ok=True)
    joblib.dump({
        'model': model, 'threshold': threshold, 'samples': len(X),
        'train_min': X.min(axis=0).tolist(),
        'train_median': np.median(X, axis=0).tolist(),
        'train_max': X.max(axis=0).tolist(),
        'trained_at': datetime.now().astimezone().isoformat(timespec='seconds'),
        'features': ['temperature', 'humidity'],
    }, MODEL)

    print(f'[AI TRAINED] {len(X)} readings')
    print(f'[AI MODEL] {MODEL}')
    print(f'[AI SCORE THRESHOLD] {threshold:.5f} (lower = more unusual)')
    print('This is a baseline novelty detector, not a calibrated safety/air-quality monitor.')


if __name__ == '__main__':
    main()
