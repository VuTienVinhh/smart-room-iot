"""T09 isolation-forest novelty detection for temperature + humidity.

Local self-trained model. The event detector requires three consecutive
out-of-distribution readings before raising a live event. No dangerous actuator
automation is performed here.
"""
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
import sqlite3
import threading
import joblib
import numpy as np

MODEL_FILE = Path(__file__).resolve().parent / 'models' / 'room_anomaly.joblib'
DB_FILE = Path(__file__).resolve().parent / 'data' / 'ai_events.sqlite3'


def ensure_database():
    DB_FILE.parent.mkdir(parents=True, exist_ok=True)
    with sqlite3.connect(DB_FILE, timeout=5) as cx:
        cx.execute('''CREATE TABLE IF NOT EXISTS events (
           id INTEGER PRIMARY KEY AUTOINCREMENT,
           timestamp TEXT NOT NULL, kind TEXT NOT NULL, source TEXT NOT NULL,
           temperature REAL NOT NULL, humidity REAL NOT NULL,
           score REAL NOT NULL, message TEXT NOT NULL
        )''')


def write_event(kind, source, temp, hum, score, message):
    ensure_database()
    now = datetime.now(timezone.utc).astimezone().isoformat(timespec='seconds')
    with sqlite3.connect(DB_FILE, timeout=5) as cx:
        cur = cx.execute('''INSERT INTO events
            (timestamp,kind,source,temperature,humidity,score,message)
            VALUES (?,?,?,?,?,?,?)''',
            (now, kind, source, float(temp), float(hum), float(score), message))
        return {'id': cur.lastrowid, 'timestamp': now, 'kind': kind,
                'source': source, 'temperature': float(temp),
                'humidity': float(hum), 'score': round(float(score), 5),
                'message': message}


def recent_events(limit=30):
    ensure_database()
    with sqlite3.connect(DB_FILE, timeout=5) as cx:
        cx.row_factory = sqlite3.Row
        rows = cx.execute('SELECT * FROM events ORDER BY id DESC LIMIT ?',
                          (min(max(int(limit), 1), 100),)).fetchall()
    return [dict(r) for r in rows]


class AIEngine:
    def __init__(self, path=MODEL_FILE, persistence=3):
        self.path = Path(path)
        self.lock = threading.RLock()
        self.persistence = persistence
        self.active = False
        self.anomaly_streak = 0
        self.normal_streak = 0
        self.bundle = None
        if self.path.exists():
            # Only load your own trained model, never files from strangers.
            self.bundle = joblib.load(self.path)
        ensure_database()

    @property
    def ready(self):
        return self.bundle is not None

    @property
    def threshold(self):
        return self.bundle['threshold'] if self.ready else None

    @property
    def baseline(self):
        return self.bundle.get('train_median') if self.ready else None

    @property
    def samples(self):
        return self.bundle['samples'] if self.ready else 0

    def inspect(self, temp, hum):
        if not self.ready:
            return None
        with self.lock:
            # scikit-learn: smaller score_samples => more abnormal.
            score = float(self.bundle['model'].score_samples(
                np.array([[float(temp), float(hum)]], dtype=float)
            )[0])
            return {'score': round(score, 5),
                    'outlier': bool(score < self.threshold),
                    'threshold': round(self.threshold, 5)}

    def update(self, temp, hum):
        """Run for a LIVE telemetry sample. Returns (result, optional new event)."""
        pred = self.inspect(temp, hum)
        if pred is None:
            return {'status': 'NO_MODEL', 'active': False,
                    'score': None, 'outlier': None}, None

        event = None
        with self.lock:
            if pred['outlier']:
                self.anomaly_streak += 1
                self.normal_streak = 0
                if not self.active and self.anomaly_streak >= self.persistence:
                    self.active = True
                    event = write_event('AI_ANOMALY', 'LIVE', temp, hum,
                                        pred['score'], 'Sustained unusual room measurements detected by Isolation Forest')
            else:
                self.normal_streak += 1
                self.anomaly_streak = 0
                if self.active and self.normal_streak >= self.persistence:
                    self.active = False
                    event = write_event('AI_RECOVERED', 'LIVE', temp, hum,
                                        pred['score'], 'Room measurements returned to the learned baseline')

            status = 'ANOMALY' if self.active else ('SUSPECT' if pred['outlier'] else 'NORMAL')
            return {'status': status, 'active': self.active,
                    'score': pred['score'], 'outlier': pred['outlier']}, event
