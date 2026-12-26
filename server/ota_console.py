from contextlib import contextmanager
from datetime import datetime, timezone
from io import BytesIO
import json
from secrets import token_hex
import sqlite3
from threading import Lock
from time import time
from zipfile import ZipFile


ACTIVE = ("waiting", "downloading", "confirming")
RECOVERY_TIMEOUT = 900
CURRENT_SOURCE = 0
DEVICE_ERRORS = ("auth", "flash", "image", "timeout", "changed", "format")


class OtaConflict(ValueError):
    pass


def utc_now():
    return datetime.now(timezone.utc).isoformat()


class OtaConsole:
    def __init__(self, path, load_package):
        self.path = path
        self.load_package = load_package
        self.lock = Lock()
        self.settings_profiles = {}
        self.settings_seen = 0
        self.settings_update = None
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
                    status TEXT NOT NULL, deadline INTEGER NOT NULL, error TEXT, project TEXT
                );
                CREATE TABLE IF NOT EXISTS recovery_builder (
                    id INTEGER PRIMARY KEY, versions TEXT NOT NULL, seen INTEGER NOT NULL,
                    projects TEXT NOT NULL DEFAULT '[]'
                );
            """)
            if not any(row["name"] == "project" for row in db.execute("PRAGMA table_info(recovery_requests)")):
                db.execute("ALTER TABLE recovery_requests ADD COLUMN project TEXT")
            if not any(row["name"] == "projects" for row in db.execute("PRAGMA table_info(recovery_builder)")):
                db.execute("ALTER TABLE recovery_builder ADD COLUMN projects TEXT NOT NULL DEFAULT '[]'")
            columns = {row["name"] for row in db.execute("PRAGMA table_info(jobs)")}
            for name, definition in (
                ("error", "TEXT"),
                ("wire_bytes", "INTEGER"),
                ("retransmit_bytes", "INTEGER"),
                ("sent_ranges", "TEXT NOT NULL DEFAULT '[]'"),
            ):
                if name not in columns:
                    db.execute(f"ALTER TABLE jobs ADD COLUMN {name} {definition}")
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
            """INSERT INTO jobs(version, status, created_at, updated_at, wire_bytes, retransmit_bytes)
               VALUES (?, 'waiting', ?, ?, 0, 0)""",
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
    def builder_options(db):
        builder = db.execute(
            "SELECT versions, projects FROM recovery_builder WHERE seen>?", (int(time()) - 20,)).fetchone()
        return (json.loads(builder["versions"]), json.loads(builder["projects"])) if builder else ([], [])

    def request_recovery(self, source):
        if type(source) is not int or not 1 <= source <= 0xffffffff:
            raise ValueError("INVALID_VERSION")
        return self.request_build(source)

    def request_build(self, source=CURRENT_SOURCE, project=None):
        with self.database() as db:
            if self.active_job(db):
                raise OtaConflict("UPGRADE_IN_PROGRESS")
            if self.settings_status() and self.settings_update["status"] == "pending":
                raise OtaConflict("SETTINGS_PENDING")
            latest = self.recovery_status(db)
            if latest and latest["status"] in ("queued", "building"):
                raise OtaConflict("RECOVERY_IN_PROGRESS")
            versions, projects = self.builder_options(db)
            if source not in versions:
                raise OtaConflict("BUILDER_OFFLINE" if source == CURRENT_SOURCE
                                  else "RECOVERY_SOURCE_UNAVAILABLE")
            if source == CURRENT_SOURCE and (project is not None or projects):
                if project is None and len(projects) == 1:
                    project = projects[0]
                if project not in projects:
                    raise OtaConflict("INVALID_BUILD_PROJECT")
            if source != CURRENT_SOURCE and not db.execute(
                    "SELECT 1 FROM releases WHERE version=?", (source,)).fetchone():
                raise ValueError("UNKNOWN_VERSION")
            db.execute("DELETE FROM recovery_requests")
            request = db.execute("""INSERT INTO recovery_requests(id, source, status, deadline, project)
                                    VALUES (?, ?, 'queued', ?, ?)""",
                                 (latest["id"] + 1 if latest else 1, source, int(time()) + 60, project))
            return {"id": request.lastrowid}

    def settings_status(self):
        update = self.settings_update
        if update and update["status"] == "pending" and update["deadline"] <= time():
            update["status"] = "timeout"
        return update

    def request_settings(self, data):
        project = data.get("project")
        paths = {key: data.get(key) for key in ("project_root", "output_dir")}
        if (type(project) is not str or any(type(path) is not str or len(path) > 512
                or (path and not path.isprintable()) for path in paths.values()) or not paths["project_root"]):
            raise ValueError("INVALID_SETTINGS")
        with self.database() as db:
            if time() - self.settings_seen >= 20:
                raise OtaConflict("BUILDER_OFFLINE")
            if project not in self.settings_profiles:
                raise OtaConflict("INVALID_BUILD_PROJECT")
            if self.active_job(db):
                raise OtaConflict("UPGRADE_IN_PROGRESS")
            build = self.recovery_status(db)
            if build and build["status"] in ("queued", "building"):
                raise OtaConflict("RECOVERY_IN_PROGRESS")
            last = self.settings_status()
            if last and last["status"] == "pending":
                raise OtaConflict("SETTINGS_PENDING")
            update_id = token_hex(8)
            self.settings_update = dict(paths, id=update_id, project=project, status="pending", deadline=time() + 30)
            return {"id": update_id}

    def sync_settings(self, profiles, result):
        if (not isinstance(profiles, dict) or len(profiles) > 8 or any(
            not 1 <= len(name) <= 40 or not isinstance(paths, dict)
            or set(paths) != {"project_root", "output_dir"}
            or any(type(path) is not str or len(path) > 512 for path in paths.values())
            for name, paths in profiles.items()
        )):
            raise ValueError("INVALID_SETTINGS")
        with self.lock:
            self.settings_profiles, self.settings_seen = profiles, time()
            update = self.settings_status()
            if not update or update["status"] != "pending" or update["project"] not in profiles:
                return None
            if result is not None:
                if (not isinstance(result, dict) or result.get("id") != update["id"]
                        or result.get("status") not in ("saved", "path", "project", "write")):
                    raise ValueError("INVALID_SETTINGS_RESULT")
                update["status"] = result["status"]
                return None
            return {key: value for key, value in update.items() if key not in ("deadline", "status")}

    def claim_recovery(self, versions, local_max, current=False, projects=None):
        if projects is None:
            projects = []
        if (not isinstance(versions, list) or len(versions) > 128
                or any(type(v) is not int or not 1 <= v <= 0xffffffff for v in versions)
                or type(local_max) is not int or not 0 <= local_max <= 0xffffffff
                or type(current) is not bool
                or not isinstance(projects, list) or len(projects) > 8
                or any(type(name) is not str or not 1 <= len(name) <= 40 or not name.isprintable()
                       for name in projects)
                or len(projects) != len(set(projects))):
            raise ValueError("INVALID_BUILDER")
        if current:
            versions = [CURRENT_SOURCE, *versions]
        with self.database() as db:
            now = int(time())
            db.execute("""INSERT OR REPLACE INTO recovery_builder(id, versions, seen, projects)
                          VALUES (1, ?, ?, ?)""", (json.dumps(versions), now, json.dumps(projects)))
            request = self.recovery_status(db)
            if (not request or request["status"] != "queued" or request["source"] not in versions
                    or (request["project"] is not None and request["project"] not in projects)):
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
            assignment = {"id": request["id"], "source": request["source"], "version": version}
            if request["project"] is not None:
                assignment["project"] = request["project"]
            return assignment

    def finish_recovery(self, request_id, archive=None, *, built=None):
        with self.database() as db:
            request = self.recovery_status(db)
            if not request or request["id"] != request_id or request["status"] != "building":
                raise OtaConflict("RECOVERY_NOT_ACTIVE")
            if (request["source"] == CURRENT_SOURCE) != (built is not None):
                raise ValueError("INVALID_BUILD_RESULT")
            if built:
                db.execute("UPDATE recovery_requests SET status='ready' WHERE id=?", (request_id,))
                return None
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
            sources, projects = self.builder_options(db)
            settings = self.settings_status()
            return {
                "device": dict(row) if row else None,
                "recovery": self.recovery_status(db),
                "builder_online": CURRENT_SOURCE in sources,
                "builder_projects": projects,
                "project_settings": self.settings_profiles if time() - self.settings_seen < 20 else {},
                "settings_update": {key: settings[key] for key in ("id", "status")} if settings else None,
                "recovery_versions": [version for version in sources if version != CURRENT_SOURCE],
                "releases": [dict(row) for row in db.execute(
                    """SELECT releases.version, created_at, restored_from FROM releases
                       LEFT JOIN recovery_releases USING (version) ORDER BY releases.version DESC""")],
                "jobs": [dict(row) for row in db.execute(
                    """SELECT id, jobs.version, status, slot, written, size, jobs.created_at, updated_at,
                              error, wire_bytes, retransmit_bytes, restored_from FROM jobs
                       LEFT JOIN recovery_releases USING (version) ORDER BY id DESC LIMIT 30""")],
            }

    def report_failure(self, data):
        slot, key, error, offset = data["ab"], data["job"], data["err"], data["at"]
        if (slot not in ("A", "B") or not isinstance(key, str) or len(key) != 16
                or any(c not in "0123456789abcdef" for c in key) or not 0 < int(key, 16) < 2**63
                or error not in DEVICE_ERRORS or type(offset) is not int or offset < 0):
            raise ValueError("invalid_ota_failure")
        with self.database() as db:
            job = self.active_job(db)
            if job and job["id"] == int(key, 16) and job["slot"] == slot and offset <= job["size"]:
                db.execute("""UPDATE jobs SET status='failed', error=?, written=?, updated_at=?
                              WHERE id=?""", (error, offset, utc_now(), job["id"]))
                db.commit()
                self.offers = {}
        return f"OTA3 ACK {key}\n".encode("ascii")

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
                    return build_reply(data, {}), None
                if job and reply.startswith(b"OTA3 META "):
                    if job["slot"] is None:
                        size = len(self.offers[slot][2].content)
                        db.execute("UPDATE jobs SET slot=?, size=?, updated_at=? WHERE id=?",
                                   (slot, size, now, job["id"]))
                    elif job["slot"] != slot:
                        return build_reply(data, {}), None
                    if data.get("diag") is True:
                        reply = reply[:-1] + f" {job['id']:016x}\n".encode("ascii")
            elif job and slot == job["slot"] and reply.startswith(b"OTA3 0"):
                # A request acknowledges bytes already written, while its reply only offers more.
                offset = data["at"]
                db.execute("UPDATE jobs SET status=?, written=?, updated_at=? WHERE id=?",
                           ("downloading", offset, now, job["id"]))
                return reply, job["id"]
            return reply, None

    def batch_sent(self, job_id, requested, offset, frames, block_bytes):
        with self.database() as db:
            job = db.execute("SELECT * FROM jobs WHERE id=?", (job_id,)).fetchone()
            end = min(job["size"], offset + frames.count(b"\n") * block_bytes)
            ranges = json.loads(job["sent_ranges"])
            repeated = sum(max(0, min(end, stop) - max(offset, start)) for start, stop in ranges)
            merged = []
            for start, stop in sorted(ranges + [[offset, end]]):
                if merged and start <= merged[-1][1]:
                    merged[-1][1] = max(stop, merged[-1][1])
                else:
                    merged.append([start, stop])
            confirming = job["status"] == "downloading" and job["written"] == requested and end == job["size"]
            db.execute("""UPDATE jobs SET wire_bytes=wire_bytes+?,
                          retransmit_bytes=retransmit_bytes+?, sent_ranges=?,
                          status=?, updated_at=? WHERE id=?""",
                       (len(frames), repeated, json.dumps(merged), "confirming" if confirming else job["status"],
                        utc_now() if confirming else job["updated_at"], job_id))
