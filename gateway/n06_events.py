"""N06: read-only event-history UI for the Smart Room AI Gateway.

Reads the existing T09 SQLite database. No schema changes, no COM port usage,
no MQTT publishing and no device-control routes.
"""

import csv
import io
import math
import sqlite3
from pathlib import Path

from flask import Blueprint, Response, jsonify, render_template, request


events_blueprint = Blueprint("n06_events", __name__)
DB_FILE = Path(__file__).resolve().parent / "data" / "ai_events.sqlite3"
PER_PAGE = 20
MAX_CSV_ROWS = 10000


def _connect():
    # URI read-only mode: do not create/alter the T09 DB during browsing.
    if not DB_FILE.is_file():
        return None
    uri = DB_FILE.resolve().as_uri() + "?mode=ro"
    cx = sqlite3.connect(uri, uri=True, timeout=5)
    cx.row_factory = sqlite3.Row
    return cx


def _filters():
    source = request.args.get("source", "ALL").upper()
    if source not in {"ALL", "LIVE", "SIMULATED"}:
        source = "ALL"
    kind = request.args.get("kind", "ALL").upper()[:80]
    # The user's event kind is a bound SQL parameter, never interpolated.
    if kind == "":
        kind = "ALL"
    since = request.args.get("from", "")[:10]
    until = request.args.get("to", "")[:10]
    # Accept only ISO calendar dates (YYYY-MM-DD); empty dates mean no filter.
    import datetime
    def valid_date(s):
        if not s:
            return ""
        try:
            return s if datetime.date.fromisoformat(s).isoformat() == s else ""
        except ValueError:
            return ""
    return source, kind, valid_date(since), valid_date(until)


def _where(source, kind, since, until):
    predicates = []
    params = []
    if source != "ALL":
        predicates.append("source = ?")
        params.append(source)
    if kind != "ALL":
        predicates.append("kind = ?")
        params.append(kind)
    if since:
        predicates.append("substr(timestamp, 1, 10) >= ?")
        params.append(since)
    if until:
        predicates.append("substr(timestamp, 1, 10) <= ?")
        params.append(until)
    return " WHERE " + " AND ".join(predicates) if predicates else "", params


def _safe_integer(value, default, maximum):
    try:
        return min(max(int(value), 1), maximum)
    except (ValueError, TypeError):
        return default


@events_blueprint.get("/n06/events")
def event_page():
    return render_template("n06_events.html")


@events_blueprint.get("/api/n06/events")
def list_events():
    cx = _connect()
    if cx is None:
        return jsonify({"items": [], "total": 0, "page": 1, "pages": 0,
                        "per_page": PER_PAGE, "kinds": [], "db_exists": False})
    source, kind, since, until = _filters()
    where, params = _where(source, kind, since, until)
    page = _safe_integer(request.args.get("page", 1), 1, 50000)
    with cx:
        total = cx.execute("SELECT COUNT(*) FROM events" + where, params).fetchone()[0]
        pages = math.ceil(total / PER_PAGE)
        page = min(page, max(1, pages))
        rows = cx.execute(
            "SELECT id, timestamp, source, kind, temperature, humidity, score, message "
            "FROM events" + where + " ORDER BY id DESC LIMIT ? OFFSET ?",
            [*params, PER_PAGE, (page - 1) * PER_PAGE],
        ).fetchall()
        kinds = [row[0] for row in cx.execute("SELECT DISTINCT kind FROM events ORDER BY kind")]
    cx.close()
    return jsonify({"items": [dict(row) for row in rows], "total": total,
                    "page": page, "pages": pages, "per_page": PER_PAGE,
                    "kinds": kinds, "db_exists": True})


def _csv_value(value):
    # Protect against spreadsheet formula injection for future free-text events.
    if isinstance(value, str) and value.lstrip().startswith(("=", "+", "-", "@")):
        return "'" + value
    return value


@events_blueprint.get("/api/n06/events.csv")
def export_events():
    cx = _connect()
    output = io.StringIO(newline="")
    writer = csv.writer(output)
    fields = ["id", "timestamp", "source", "kind", "temperature", "humidity", "score", "message"]
    writer.writerow(fields)
    if cx is not None:
        source, kind, since, until = _filters()
        where, params = _where(source, kind, since, until)
        with cx:
            rows = cx.execute(
                "SELECT " + ", ".join(fields) + " FROM events" + where +
                " ORDER BY id DESC LIMIT ?", [*params, MAX_CSV_ROWS]
            ).fetchall()
            for row in rows:
                writer.writerow([_csv_value(row[column]) for column in fields])
        cx.close()
    return Response(output.getvalue().encode("utf-8-sig"), mimetype="text/csv",
                    headers={"Content-Disposition": "attachment; filename=smartroom_n06_events.csv",
                             "Cache-Control": "no-store"})
