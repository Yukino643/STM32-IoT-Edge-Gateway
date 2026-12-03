from contextlib import contextmanager
from datetime import datetime, timezone
from io import BytesIO
import json
import sqlite3
from threading import Lock
from time import time
from zipfile import ZipFile


ACTIVE = ("waiting", "downloading", "confirming")
RECOVERY_TIMEOUT = 900


class OtaConflict(ValueError):
    pass


def utc_now():
    return datetime.now(timezone.utc).isoformat()


class OtaConsole:
    def __init__(self, path, load_package):
        self.path = path
        self.load_package = load_package
        self.lock = Lock()
        with self.database() as db:
            db.executescript("""
                CREATE TABLE IF NOT EXISTS releases (
                    version INTEGER PRIMARY KEY, created_at TEXT NOT NULL, archive BLOB NOT NULL
                );
                CREATE TABLE IF NOT EXISTS recovery_releases (
                    version INTEGER PRIMARY KEY REFERENCES releases(version), restored_from INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS jobs (
                    id INTEGER PRIMARY KEY, version INTEGER NOT NULL, status TEXT NOT NULL,
                    slot TEXT, written INTEGER NOT NULL DEFAULT 0, size INTEGER,
                    created_at TEXT NOT NULL, updated_at TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS device (
                    id INTEGER PRIMARY KEY, version INTEGER NOT NULL, slot TEXT NOT NULL,
                    floor INTEGER NOT NULL, seen_at TEXT NOT NULL, upgraded_at TEXT
                );
                CREATE TABLE IF NOT EXISTS sessions (
                    key BLOB PRIMARY KEY, expires_at INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS recovery_requests (
                    id INTEGER PRIMARY KEY, source INTEGER NOT NULL, version INTEGER,
                    status TEXT NOT NULL, deadline INTEGER NOT NULL, error TEXT
                );
                CREATE TABLE IF NOT EXISTS recovery_builder (
                    id INTEGER PRIMARY KEY, versions TEXT NOT NULL, seen INTEGER NOT NULL
                );
            """)
            job = self.active_job(db)
            self.offers = self.load_offers(db, job["version"]) if job else {}

    @contextmanager
    def database(self):
        with self.lock:
            db = sqlite3.connect(self.path)
            db.row_factory = sqlite3.Row
            try:
                with db:
                    yield db
            finally:
                db.close()

    @staticmethod
    def active_job(db):
        return db.execute(
            "SELECT * FROM jobs WHERE status IN (?, ?, ?) ORDER BY id DESC LIMIT 1", ACTIVE
        ).fetchone()

    def has_session(self, key):
        with self.database() as db:
            return db.execute("SELECT 1 FROM sessions WHERE key=? AND expires_at>?",
                              (key, int(time()))).fetchone() is not None

    def replace_session(self, previous, key, age):
        now = int(time())
        with self.database() as db:
            db.execute("DELETE FROM sessions WHERE key=? OR expires_at<=?", (previous, now))
            if key is not None:
                db.execute("INSERT INTO sessions VALUES (?, ?)", (key, now + age))

    def load_offers(self, db, version):
        archive = db.execute("SELECT archive FROM releases WHERE version=?", (version,)).fetchone()
        return self.load_package(BytesIO(archive["archive"]))

    def read_release(self, archive):
        offers = self.load_package(BytesIO(archive))
        version = offers["A"][0]
        restored_from = None
        with ZipFile(BytesIO(archive)) as package:
            if "release.json" in package.namelist():
                with package.open("release.json") as source:
                    content = source.read(257)
                if len(content) > 256:
                    raise ValueError("Invalid recovery metadata")
                metadata = json.loads(content)
                restored_from = metadata.get("restored_from") if isinstance(metadata, dict) else None
                if type(restored_from) is not int or not 1 <= restored_from < version:
                    raise ValueError("Invalid recovery source version")
        return offers, version, restored_from

    @staticmethod
    def save_release(db, archive, version, restored_from):
        previous = db.execute("SELECT archive FROM releases WHERE version=?", (version,)).fetchone()
        if previous is None:
            db.execute("INSERT INTO releases VALUES (?, ?, ?)", (version, utc_now(), archive))
            if restored_from:
                db.execute("INSERT INTO recovery_releases VALUES (?, ?)", (version, restored_from))
        elif previous["archive"] != archive:
            raise OtaConflict("VERSION_ALREADY_REGISTERED")

    def register(self, archive):
        _, version, restored_from = self.read_release(archive)
        with self.database() as db:
            self.save_release(db, archive, version, restored_from)
        result = {"version": version}
        if restored_from:
            result["restored_from"] = restored_from
        return result

    def start(self, version):
        if type(version) is not int or not 1 <= version <= 0xffffffff:
            raise ValueError("INVALID_VERSION")
        with self.database() as db:
            if self.active_job(db):
                raise OtaConflict("UPGRADE_IN_PROGRESS")
            recovery = self.recovery_status(db)
            if recovery and recovery["status"] in ("queued", "building"):
                raise OtaConflict("RECOVERY_IN_PROGRESS")
            if not db.execute("SELECT 1 FROM releases WHERE version=?", (version,)).fetchone():
                raise ValueError("UNKNOWN_VERSION")
            return self.start_job(db, version, self.load_offers(db, version))

    def start_job(self, db, version, offers):
        device = db.execute("SELECT floor FROM device WHERE id=1").fetchone()
        if device and version <= device["floor"]:
            raise OtaConflict("VERSION_NOT_ABOVE_FLOOR")
        now = utc_now()
        job = db.execute(
            "INSERT INTO jobs(version, status, created_at, updated_at) VALUES (?, 'waiting', ?, ?)",
            (version, now, now),
        )
        db.commit()
        self.offers = offers
        return {"id": job.lastrowid}

    @staticmethod
    def recovery_status(db):
        row = db.execute("SELECT * FROM recovery_requests").fetchone()
        if not row:
            return None
        status = dict(row)
        if status.pop("deadline") <= int(time()) and status["status"] in ("queued", "building"):
            db.execute("UPDATE recovery_requests SET status='failed', error='RECOVERY_TIMEOUT' WHERE id=?",
                       (row["id"],))
            status.update(status="failed", error="RECOVERY_TIMEOUT")
        return status

    @staticmethod
    def recovery_versions(db):
        builder = db.execute("SELECT versions FROM recovery_builder WHERE seen>?", (int(time()) - 20,)).fetchone()
        return json.loads(builder["versions"]) if builder else []

    def request_recovery(self, source):
        if type(source) is not int or not 1 <= source <= 0xffffffff:
            raise ValueError("INVALID_VERSION")
        with self.database() as db:
            if self.active_job(db):
                raise OtaConflict("UPGRADE_IN_PROGRESS")
            latest = self.recovery_status(db)
            if latest and latest["status"] in ("queued", "building"):
                raise OtaConflict("RECOVERY_IN_PROGRESS")
            if source not in self.recovery_versions(db):
                raise OtaConflict("RECOVERY_SOURCE_UNAVAILABLE")
            if not db.execute("SELECT 1 FROM releases WHERE version=?", (source,)).fetchone():
                raise ValueError("UNKNOWN_VERSION")
            db.execute("DELETE FROM recovery_requests")
            request = db.execute("""INSERT INTO recovery_requests(id, source, status, deadline)
                                    VALUES (?, ?, 'queued', ?)""",
                                 (latest["id"] + 1 if latest else 1, source, int(time()) + 60))
            return {"id": request.lastrowid}

    def claim_recovery(self, versions, local_max):
        if (not isinstance(versions, list) or len(versions) > 128
                or any(type(v) is not int or not 1 <= v <= 0xffffffff for v in versions)
                or type(local_max) is not int or not 0 <= local_max <= 0xffffffff):
            raise ValueError("INVALID_BUILDER")
        with self.database() as db:
            now = int(time())
            db.execute("INSERT OR REPLACE INTO recovery_builder VALUES (1, ?, ?)", (json.dumps(versions), now))
            request = self.recovery_status(db)
            if not request or request["status"] != "queued" or request["source"] not in versions:
                return None
            newest = db.execute("SELECT COALESCE(MAX(version), 0) FROM releases").fetchone()[0]
            floor = db.execute("SELECT floor FROM device WHERE id=1").fetchone()
            version = max(local_max, newest, floor["floor"] if floor else 0, request["source"]) + 1
            if version > 0xffffffff:
                db.execute("UPDATE recovery_requests SET status='failed', error='VERSION_EXHAUSTED' WHERE id=?",
                           (request["id"],))
                return None
            db.execute("UPDATE recovery_requests SET status='building', version=?, deadline=? WHERE id=?",
                       (version, now + RECOVERY_TIMEOUT, request["id"]))
            return {"id": request["id"], "source": request["source"], "version": version}

    def finish_recovery(self, request_id, archive=None):
        with self.database() as db:
            request = self.recovery_status(db)
            if not request or request["id"] != request_id or request["status"] != "building":
                raise OtaConflict("RECOVERY_NOT_ACTIVE")
            if archive is None:
                db.execute("UPDATE recovery_requests SET status='failed', error='RECOVERY_BUILD_FAILED' WHERE id=?",
                           (request_id,))
                return None
            offers, version, source = self.read_release(archive)
            if version != request["version"] or source != request["source"]:
                raise ValueError("INVALID_RECOVERY_PACKAGE")
            if self.active_job(db):
                raise OtaConflict("UPGRADE_IN_PROGRESS")
            self.save_release(db, archive, version, source)
            db.execute("UPDATE recovery_requests SET status='dispatched' WHERE id=?", (request_id,))
            return self.start_job(db, version, offers)

    def stop(self, job_id):
        with self.database() as db:
            job = self.active_job(db)
            if type(job_id) is not int or job is None or job_id != job["id"]:
                raise OtaConflict("NO_MATCHING_ACTIVE_JOB")
            db.execute("UPDATE jobs SET status='stopped', updated_at=? WHERE id=?", (utc_now(), job_id))
            db.commit()
            self.offers = {}

    def snapshot(self, admin=False, include_history=False):
        with self.database() as db:
            row = db.execute("SELECT version, slot, floor, seen_at, upgraded_at FROM device").fetchone()
            if not admin:
                device = {"version": row["version"], "upgraded_at": row["upgraded_at"]} if row else None
                if not include_history:
                    return device
                return {
                    "device": device,
                    "history": [dict(job) for job in db.execute(
                        "SELECT version, slot, status, updated_at FROM jobs ORDER BY id DESC")],
                }
            return {
                "device": dict(row) if row else None,
                "recovery": self.recovery_status(db),
                "recovery_versions": self.recovery_versions(db),
                "releases": [dict(row) for row in db.execute(
                    """SELECT releases.version, created_at, restored_from FROM releases
                       LEFT JOIN recovery_releases USING (version) ORDER BY releases.version DESC""")],
                "jobs": [dict(row) for row in db.execute(
                    """SELECT jobs.*, restored_from FROM jobs
                       LEFT JOIN recovery_releases USING (version) ORDER BY id DESC LIMIT 30""")],
            }

    def reply(self, data, build_reply):
        with self.database() as db:
            reply = build_reply(data, self.offers)
            job = self.active_job(db)
            now = utc_now()
            slot = data["ab"]
            if "run" in data:
                running, floor = data["run"], data["v"]
                status = None
                if job and running == job["version"]:
                    status = "succeeded"
                elif job and job["version"] <= floor:
                    status = "failed" if job["slot"] else "blocked"
                db.execute("""
                    INSERT INTO device VALUES (1, ?, ?, ?, ?, ?)
                    ON CONFLICT(id) DO UPDATE SET version=excluded.version, slot=excluded.slot,
                    floor=excluded.floor, seen_at=excluded.seen_at,
                    upgraded_at=CASE WHEN excluded.upgraded_at IS NOT NULL THEN excluded.upgraded_at
                                    WHEN device.version=excluded.version THEN device.upgraded_at END
                """, (running, "B" if slot == "A" else "A", floor, now,
                      now if status == "succeeded" else None))
                if status:
                    db.execute("""UPDATE jobs SET status=?, updated_at=?,
                        written=CASE WHEN ?='succeeded' THEN COALESCE(size, written) ELSE written END
                        WHERE id=?""", (status, now, status, job["id"]))
                    db.commit()
                    self.offers = {}
                    return build_reply(data, {})
                if job and reply.startswith(b"OTA3 META ") and job["slot"] is None:
                    size = len(self.offers[slot][2].content)
                    db.execute("UPDATE jobs SET slot=?, size=?, updated_at=? WHERE id=?",
                               (slot, size, now, job["id"]))
            elif job and slot == job["slot"] and reply.startswith(b"OTA3 0"):
                # A request acknowledges bytes already written, while its reply only offers more.
                offset = data["at"]
                db.execute("UPDATE jobs SET status=?, written=?, updated_at=? WHERE id=?",
                           ("downloading", offset, now, job["id"]))
            return reply

    def batch_sent(self, data, reply, block_bytes):
        if "at" not in data or not reply.startswith(b"OTA3 0"):
            return
        with self.database() as db:
            job = self.active_job(db)
            if (job and job["status"] == "downloading" and job["slot"] == data["ab"]
                    and job["written"] == data["at"]
                    and self.offers[data["ab"]][2].checksum == data["crc"]
                    and data["at"] + reply.count(b"\n") * block_bytes >= job["size"]):
                db.execute("UPDATE jobs SET status='confirming', updated_at=? WHERE id=?",
                           (utc_now(), job["id"]))
