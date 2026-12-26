import asyncio
from base64 import b64encode
from collections import OrderedDict, deque
from datetime import datetime, timedelta, timezone
from hashlib import sha512
from hmac import compare_digest, digest
from http.cookies import CookieError, SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import logging
import math
import os
from pathlib import Path
from secrets import token_urlsafe
import signal
from struct import unpack_from
from threading import Lock, Thread
from urllib.parse import parse_qs, urlsplit
from zipfile import BadZipFile, ZipFile
from zlib import crc32

from ota_console import OtaConflict, OtaConsole


MAX_FRAME_BYTES = 512
GATEWAY_DEVICE_ID = "gateway-01"
OTA_SESSION_COOKIE = "__Host-gateway-ota"
OTA_SESSION_AGE = 30 * 24 * 60 * 60
MAX_CONNECTIONS = 16
HISTORY_LIMIT = 30
TELEMETRY_SESSIONS = 64
METRIC_RANGES = (
    ("temperature", -273.15, 500),
    ("humidity", 0, 100),
    ("pressure_hpa", 1, 2000),
)
RS485_STATES = ("ok", "waiting", "timeout", "stale", "error")
OTA_DOWNLOAD_FILE = "gateway-ota-download-A.bin"
OTA_REMOTE_B_FILE = "gateway-ota-remote-B.bin"
OTA_AB_RELEASE_FILE = "gateway-ota-release.zip"
OTA_SIGNED_MANIFEST_BYTES = 156
OTA_BLOCK_BYTES = 80
OTA_AB_BLOCK_BYTES = 168
OTA_AB_WINDOW_BLOCKS = 64
OTA_AB_BURST_BYTES = 32 * (OTA_AB_BLOCK_BYTES * 4 // 3 + 24)
OTA_AB_BURST_GAP = 0.85  # Allow a full burst to drain over 115200 8N1.
OTA_MAX_BYTES = 384 * 1024
OTA_VECTOR_BYTES = 0x188
OTA_SLOT_A_BASE = 0x08020000
OTA_SLOT_B_BASE = 0x08080000


class Samples:
    def __init__(self, history=(), rs485=None):
        self._history = deque(history, maxlen=HISTORY_LIMIT)
        self._values = {False: {}, True: {}}
        for sample in self._history:
            self._values[sample["test"]].update(
                (key, sample[key]) for key, _, _ in METRIC_RANGES if key in sample)
        self._rs485 = rs485
        self._sequences = OrderedDict()
        self._lock = Lock()

    def accept(self, sample, key, age_ms):
        session, sequence = key[:16], int(key[16:], 16)
        # TCP receiver calls this without an await; HTTP only reads the sample store.
        if sequence > self._sequences.get(session, 0):
            self.append(sample, age_ms)
            logging.info("accepted gateway-01 sample (test=%s)", sample["test"])
            self._sequences[session] = sequence
        self._sequences.move_to_end(session)
        if len(self._sequences) > TELEMETRY_SESSIONS:
            self._sequences.popitem(last=False)

    def append(self, sample, age_ms=0):
        with self._lock:
            now = datetime.now(timezone.utc)
            sampled = now - timedelta(milliseconds=age_ms)
            if "rs485" in sample:
                point = sample["rs485"]
                age = point.get("age_ms")
                snapshot = {
                    "station": point["station"],
                    "status": point["status"],
                    "raw": point.get("raw"),
                    "time": now.isoformat(),
                    "sampled_at": (sampled - timedelta(milliseconds=age)).isoformat()
                    if age is not None else None,
                }
                if not sample["test"]:
                    self._rs485 = snapshot
                return snapshot
            updates = {key: sample[key] for key, _, _ in METRIC_RANGES if key in sample}
            values = self._values[sample["test"]]
            values.update(updates)
            snapshot = {
                **values,
                "cached": sample["cached"],
                "test": sample["test"],
                "time": sampled.isoformat(),
                "updated": list(updates),
            }
            self._history.append(snapshot)
            return snapshot

    def last(self, count):
        with self._lock:
            return list(self._history)[-count:]

    def latest_rs485(self):
        with self._lock:
            return self._rs485


def decode_rs485(point):
    if not isinstance(point, dict):
        raise ValueError("invalid_rs485")
    station, status = point.get("station"), point.get("status")
    if type(station) is not int or not 1 <= station <= 247 or status not in RS485_STATES:
        raise ValueError("invalid_rs485")
    raw, age = point.get("raw"), point.get("age_ms")
    if status == "ok":
        if type(raw) is not int or not 0 <= raw <= 65535:
            raise ValueError("invalid_rs485_raw")
        if type(age) is not int or not 0 <= age <= 4294967295:
            raise ValueError("invalid_rs485_age")
        return {"station": station, "status": status, "raw": raw, "age_ms": age}
    if raw is not None or age is not None:
        raise ValueError("invalid_rs485_state")
    return {"station": station, "status": status}


def decode_authenticated(frame, token):
    data = json.loads(frame.decode("utf-8"))
    if not isinstance(data, dict):
        raise ValueError("invalid_sample")
    supplied = data.get("token")
    if not isinstance(supplied, str) or not compare_digest(
        supplied.encode("utf-8"), token
    ):
        raise PermissionError("unauthorized")
    if data.get("device_id") != GATEWAY_DEVICE_ID:
        raise ValueError("unknown_device")
    return data


def decode_sample(frame, token):
    return decode_telemetry(decode_authenticated(frame, token))


def decode_telemetry(data):
    if "test" in data and type(data["test"]) is not bool:
        raise ValueError("invalid_test")
    if "rs485" in data:
        if any(data.get(key) is not None for key, _, _ in METRIC_RANGES):
            raise ValueError("mixed_sources")
        return {"test": data.get("test", False), "rs485": decode_rs485(data["rs485"])}

    updates = {}
    for key, lower, upper in METRIC_RANGES:
        value = data.get(key)
        if value is None:
            continue
        if type(value) not in (int, float) or not lower <= value <= upper or not math.isfinite(value):
            raise ValueError("invalid_" + key)
        updates[key] = value
    if not updates:
        raise ValueError("no_metrics")
    return {"cached": False, "test": data.get("test", False), **updates}


def queued_sample(data):
    key, age = data.get("q"), data.get("q_age")
    if (not isinstance(key, str) or len(key) != 24 or any(c not in "0123456789abcdef" for c in key)
            or key[16:] == "00000000" or type(age) is not int or not 0 <= age <= 0xffffffff):
        raise ValueError("invalid_sample_sequence")
    return key, age


def json_bytes(data):
    return json.dumps(data, separators=(",", ":"), allow_nan=False).encode("utf-8")


def ota_probe_reply(data):
    block = data["ota_probe"]
    if data.keys() != {"device_id", "token", "ota_probe"} or type(block) is not int or not 0 <= block < 3:
        raise ValueError("invalid_ota_probe")
    content = bytes(range(block * 16, (block + 1) * 16))
    checksum = crc32(bytes([block]) + content)
    return f"OTA1 {block} {content.hex()} {checksum:08x}\n".encode("ascii")


class DownloadImage:
    def __init__(self, content):
        self.content = content
        self.checksum = f"{crc32(content):08x}"

    @classmethod
    def load(cls, path, token, base=OTA_SLOT_A_BASE):
        with path.open("rb") as source:
            image = source.read(OTA_MAX_BYTES + 1)
        return cls.validated(image, token, base)

    @classmethod
    def validated(cls, image, token, base):
        if not OTA_VECTOR_BYTES < len(image) <= OTA_MAX_BYTES:
            raise ValueError("image size outside slot")
        msp = int.from_bytes(image[:4], "little")
        reset = int.from_bytes(image[4:8], "little")
        if (not 0x20000000 < msp <= 0x20020000 or msp % 8 or not reset & 1
                or not base + OTA_VECTOR_BYTES <= (reset & ~1) < base + len(image)):
            raise ValueError("invalid slot vectors")
        if token in image:
            raise ValueError("image contains the device credential")
        return cls(image)


def load_ab_release(path, token):
    offers = {}
    with ZipFile(path) as archive:
        for slot, base in (("A", OTA_SLOT_A_BASE), ("B", OTA_SLOT_B_BASE)):
            with archive.open(f"gateway-ota-{slot}.pkg") as source:
                package = source.read(OTA_SIGNED_MANIFEST_BYTES + OTA_MAX_BYTES + 1)
            manifest = package[:OTA_SIGNED_MANIFEST_BYTES]
            content = package[OTA_SIGNED_MANIFEST_BYTES:]
            if len(manifest) != OTA_SIGNED_MANIFEST_BYTES or manifest[:16] != b"F407GW-OTA-SIG1\0":
                raise ValueError(f"invalid slot {slot} manifest")
            target, size, version = unpack_from("<III", manifest, 16)
            if target != base or size != len(content) or size % 4 or not version or sha512(content).digest() != manifest[28:92]:
                raise ValueError(f"slot {slot} image does not match its manifest")
            image = DownloadImage.validated(content, token, base)
            offers[slot] = (version, b64encode(manifest), image)
    if offers["A"][0] != offers["B"][0]:
        raise ValueError("slot packages must share a release version")
    return offers


class AbRelease:
    def __init__(self, path, token):
        self.path = path
        self.token = token
        self.stamp = None
        self.offers = {}

    def current(self):
        try:
            info = self.path.stat()
        except FileNotFoundError:
            self.stamp = None
            self.offers = {}
            return self.offers
        stamp = (info.st_ino, info.st_size, info.st_mtime_ns)
        if stamp != self.stamp:
            self.stamp = stamp
            try:
                self.offers = load_ab_release(self.path, self.token)
            except (OSError, ValueError, KeyError, BadZipFile, RuntimeError) as error:
                logging.error("OTA A/B release rejected: %s", error)
                self.offers = {}
            else:
                logging.info("OTA A/B release ready: version=%d", self.offers["A"][0])
        return self.offers


def ota_ab_reply(data, offers):
    fields = data.keys() - {"device_id", "token", "ab"}
    slot = data["ab"]
    if slot not in ("A", "B"):
        raise ValueError("invalid_ota_slot")
    offer = offers.get(slot)
    if fields == {"v", "run"} or (fields == {"v", "run", "diag"} and data["diag"] is True):
        floor, running = data["v"], data["run"]
        if type(floor) is not int or type(running) is not int or not 0 < running <= floor <= 0xffffffff:
            raise ValueError("invalid_ota_version")
        if offer is None or offer[0] <= floor:
            return b"OTA3 OFF\n"
        return f"OTA3 META {offer[2].checksum} ".encode("ascii") + offer[1] + b"\n"
    blocks = 1
    if fields == {"at", "crc"}:
        block_bytes = OTA_BLOCK_BYTES
    elif (fields in ({"at", "crc", "n"}, {"at", "crc", "n", "w"})
          and type(data["n"]) is int and data["n"] == OTA_AB_BLOCK_BYTES):
        block_bytes = OTA_AB_BLOCK_BYTES
        blocks = data.get("w", 1)
        if type(blocks) is not int or not 1 <= blocks <= OTA_AB_WINDOW_BLOCKS:
            raise ValueError("invalid_ota_window")
    else:
        raise ValueError("invalid_ota_request")
    return ota_download_reply({"ota_offset": data["at"], "ota_crc": data["crc"]},
                              offer[2] if offer else None, wire="OTA3", block_bytes=block_bytes,
                              blocks=blocks)


def ota_download_reply(data, image, remote_b=None, *, wire="OTA2", block_bytes=OTA_BLOCK_BYTES, blocks=1):
    fields = data.keys() - {"device_id", "token"}
    if "ota_slot" in fields:
        if data["ota_slot"] != "B":
            raise ValueError("invalid_ota_slot")
        image = remote_b
        fields.remove("ota_slot")
    if fields == {"ota_download"} and data["ota_download"] is True:
        if image is None:
            return b"OTA2 OFF\n"
        return f"OTA2 META {len(image.content):08x} {image.checksum}\n".encode("ascii")
    if fields != {"ota_offset", "ota_crc"}:
        raise ValueError("invalid_ota_request")
    offset, checksum = data["ota_offset"], data["ota_crc"]
    if (type(offset) is not int or not 0 <= offset < OTA_MAX_BYTES or offset % block_bytes
            or not isinstance(checksum, str) or len(checksum) != 8
            or any(c not in "0123456789abcdef" for c in checksum)):
        raise ValueError("invalid_ota_block")
    if image is None:
        return f"{wire} OFF\n".encode("ascii")
    if checksum != image.checksum:
        return f"{wire} CHANGED\n".encode("ascii")
    if offset >= len(image.content):
        raise ValueError("invalid_ota_offset")
    stop = min(len(image.content), offset + blocks * block_bytes)
    frames = []
    for position in range(offset, stop, block_bytes):
        chunk = image.content[position:position + block_bytes]
        encoded = b64encode(chunk) if block_bytes == OTA_AB_BLOCK_BYTES else chunk.hex().encode("ascii")
        prefix = f"{wire} {position:08x} ".encode("ascii") + encoded
        frames.append(prefix + f" {crc32(prefix):08x}\n".encode("ascii"))
    return b"".join(frames)


class GatewayApi(BaseHTTPRequestHandler):
    def setup(self):
        self.request.settimeout(5)
        super().setup()

    def do_GET(self):
        url = urlsplit(self.path)
        samples = self.server.samples
        if url.path == "/health":
            self._send(200, {"ok": True})
        elif url.path == "/ota" and self.server.ota:
            self._send_body(200, Path(__file__).with_name("ota.html").read_bytes(), "text/html; charset=utf-8")
        elif url.path == "/api/ota/device":
            include_history = parse_qs(url.query).get("history") == ["1"]
            status = self.server.ota.snapshot(include_history=include_history) if self.server.ota else None
            self._send(200, {"ok": True, "data": status})
        elif url.path == "/api/ota/console":
            if self.authorize_ota():
                data = self.server.ota.snapshot(admin=True)
                self._send(200, {"ok": True, "data": {"device_id": GATEWAY_DEVICE_ID, **data}})
        elif url.path == "/api/sensor/latest":
            query = parse_qs(url.query)
            if query.get("source") == ["rs485"]:
                latest = samples.latest_rs485()
            else:
                environment = samples.last(1)
                latest = environment[0] if environment else None
            if latest:
                self._send(200, {"ok": True, "code": 0, "data": latest})
            else:
                self._send(204)
        elif url.path == "/api/sensor/history":
            limit = parse_qs(url.query, keep_blank_values=True).get(
                "limit", [str(HISTORY_LIMIT)]
            )
            try:
                count = int(limit[0])
            except ValueError:
                self._send(400, {"ok": False, "code": "INVALID_LIMIT"})
                return
            if len(limit) != 1 or not 1 <= count <= HISTORY_LIMIT:
                self._send(400, {"ok": False, "code": "INVALID_LIMIT"})
                return
            self._send(200, {"ok": True, "code": 0, "data": samples.last(count)})
        else:
            self._send(404, {"ok": False, "code": "NOT_FOUND"})

    def ota_session_key(self, value):
        return digest(self.server.ota_auth, b"ota-session:" + value.encode("utf-8"), "sha256")

    def ota_session(self):
        try:
            cookie = SimpleCookie(self.headers.get("Cookie", "")).get(OTA_SESSION_COOKIE)
        except CookieError:
            return None
        if cookie and len(cookie.value) == 43:
            return self.ota_session_key(cookie.value)
        return None

    def authorize_ota(self, bearer_only=False):
        ota = self.server.ota
        if not ota:
            self._send(404, {"ok": False, "code": "NOT_FOUND"})
            return False
        auth = self.headers.get("Authorization", "").encode("utf-8")
        if auth and compare_digest(auth, self.server.ota_auth):
            return True
        if not auth and not bearer_only:
            session = self.ota_session()
            if session and ota.has_session(session):
                return self.command == "GET" or self.require_same_origin()
        self._send(401, {"ok": False, "code": "UNAUTHORIZED"})
        return False

    def require_same_origin(self):
        if self.headers.get("Sec-Fetch-Site") == "same-origin":
            return True
        self._send(403, {"ok": False, "code": "FORBIDDEN"})
        return False

    def update_ota_session(self, login):
        if not self.server.ota:
            self._send(404, {"ok": False, "code": "NOT_FOUND"})
            return
        if not self.require_same_origin() or (login and not self.authorize_ota(bearer_only=True)):
            return
        value = token_urlsafe(32) if login else ""
        key = self.ota_session_key(value) if login else None
        age = OTA_SESSION_AGE if login else 0
        self.server.ota.replace_session(self.ota_session(), key, age)
        cookie = f"{OTA_SESSION_COOKIE}={value}; Path=/; Max-Age={age}; Secure; HttpOnly; SameSite=Strict"
        self._send(200, {"ok": True}, cookie=cookie)

    def do_POST(self):
        url = urlsplit(self.path)
        path = url.path
        if path in ("/api/ota/login", "/api/ota/logout"):
            self.update_ota_session(path == "/api/ota/login")
            return
        if path not in ("/api/ota/releases", "/api/ota/jobs", "/api/ota/stop",
                        "/api/ota/build", "/api/ota/build-result",
                        "/api/ota/settings", "/api/ota/settings-sync",
                        "/api/ota/recovery", "/api/ota/recovery-claim", "/api/ota/recovery-result"):
            self._send(404, {"ok": False, "code": "NOT_FOUND"})
            return
        if not self.authorize_ota(bearer_only=path in (
                "/api/ota/recovery-claim", "/api/ota/recovery-result", "/api/ota/build-result",
                "/api/ota/settings-sync")):
            return
        recovery_result = path == "/api/ota/recovery-result"
        upload = path == "/api/ota/releases" or recovery_result
        try:
            size = int(self.headers.get("Content-Length", "0"))
            limit = 1024 * 1024 if upload else 65536 if path == "/api/ota/settings-sync" else 4096
            if not (0 if recovery_result else 1) <= size <= limit:
                raise ValueError("INVALID_BODY_SIZE")
            body = self.rfile.read(size)
            if len(body) != size:
                raise ValueError("INCOMPLETE_BODY")
            if recovery_result:
                result = self.server.ota.finish_recovery(int(parse_qs(url.query)["id"][0]), body or None)
            elif upload:
                result = self.server.ota.register(body)
            else:
                data = json.loads(body)
                if not isinstance(data, dict):
                    raise ValueError("INVALID_REQUEST")
                if path == "/api/ota/stop":
                    self.server.ota.stop(data.get("id"))
                    result = None
                elif path == "/api/ota/recovery":
                    result = self.server.ota.request_recovery(data.get("version"))
                elif path == "/api/ota/build":
                    result = self.server.ota.request_build(project=data.get("project"))
                elif path == "/api/ota/settings":
                    result = self.server.ota.request_settings(data)
                elif path == "/api/ota/settings-sync":
                    result = self.server.ota.sync_settings(data.get("profiles"), data.get("result"))
                elif path == "/api/ota/build-result":
                    request_id, success = data.get("id"), data.get("success")
                    if type(request_id) is not int or type(success) is not bool:
                        raise ValueError("INVALID_BUILD_RESULT")
                    result = self.server.ota.finish_recovery(request_id, built=success)
                elif path == "/api/ota/recovery-claim":
                    result = self.server.ota.claim_recovery(data.get("versions"), data.get("local_max"),
                                                           data.get("current", False), data.get("projects"))
                else:
                    result = self.server.ota.start(data.get("version"))
        except OtaConflict as error:
            self._send(409, {"ok": False, "code": str(error)})
        except (ValueError, KeyError, BadZipFile, OSError, RuntimeError):
            self._send(400, {"ok": False, "code": "INVALID_PACKAGE" if upload else "INVALID_REQUEST"})
        else:
            self._send(200, {"ok": True, "data": result})

    def _send(self, status, data=None, cookie=None):
        body = json_bytes(data) if data is not None else b""
        self._send_body(status, body, "application/json", cookie)

    def _send_body(self, status, body, content_type, cookie=None):
        self.send_response(status)
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        if cookie:
            self.send_header("Set-Cookie", cookie)
        if status != 204:
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, _format, *_args):
        # The front proxy can log requests when needed.
        pass


def make_receiver(samples, token, image=None, remote_b=None, ab_release=None, ota=None):
    active = 0
    last_ota_state = None

    async def receive(reader, writer):
        nonlocal active, last_ota_state
        if active >= MAX_CONNECTIONS:
            writer.close()
            return
        active += 1
        try:
            while True:
                frame = await asyncio.wait_for(reader.readline(), timeout=120)
                if not frame or not frame.endswith(b"\n"):
                    break
                if len(frame) > MAX_FRAME_BYTES:
                    break
                try:
                    data = decode_authenticated(frame, token)
                    if "ota_probe" in data:
                        writer.write(ota_probe_reply(data))
                        await asyncio.wait_for(writer.drain(), timeout=5)
                        continue
                    if data.keys() - {"device_id", "token"} == {"ab", "job", "err", "at"} and ota:
                        writer.write(ota.report_failure(data))
                        await asyncio.wait_for(writer.drain(), timeout=5)
                        continue
                    if "ab" in data:
                        reply, job_id = (ota.reply(data, ota_ab_reply) if ota else
                                         (ota_ab_reply(data, ab_release.current() if ab_release else {}), None))
                        if "run" in data:
                            state = (data["ab"], data["run"], data["v"])
                            if state != last_ota_state:
                                slot = "A" if data["ab"] == "B" else "B"
                                logging.info("OTA A/B gateway-01 running slot=%s version=%d floor=%d",
                                             slot, data["run"], data["v"])
                                last_ota_state = state
                        elif "at" in data:
                            logging.info("OTA batch slot=%s offset=%d blocks=%d wire_bytes=%d",
                                         data["ab"], data["at"], data.get("w", 1), len(reply))
                        block_bytes = OTA_AB_BLOCK_BYTES if "n" in data else OTA_BLOCK_BYTES
                        offset = data.get("at", 0)
                        for start in range(0, len(reply), OTA_AB_BURST_BYTES):
                            if start:
                                await asyncio.sleep(OTA_AB_BURST_GAP)
                            burst = reply[start:start + OTA_AB_BURST_BYTES]
                            writer.write(burst)
                            await asyncio.wait_for(writer.drain(), timeout=5)
                            if job_id is not None:
                                ota.batch_sent(job_id, data["at"], offset, burst, block_bytes)
                                offset += burst.count(b"\n") * block_bytes
                        continue
                    if data.keys() & {"ota_download", "ota_offset", "ota_crc", "ota_slot"}:
                        writer.write(ota_download_reply(data, image, remote_b))
                        await asyncio.wait_for(writer.drain(), timeout=5)
                        continue
                    sample = decode_telemetry(data)
                    if "q" in data or "q_age" in data:
                        key, age = queued_sample(data)
                        samples.accept(sample, key, age)
                        writer.write(f"TEL ACK {key}\n".encode("ascii"))
                        await asyncio.wait_for(writer.drain(), timeout=5)
                        continue
                except PermissionError:
                    writer.write(b'{"ok":false,"code":"UNAUTHORIZED"}\n')
                    await asyncio.wait_for(writer.drain(), timeout=5)
                    break
                except ValueError:
                    writer.write(b'{"ok":false,"code":"INVALID_SAMPLE"}\n')
                else:
                    saved = samples.append(sample)
                    logging.info("accepted gateway-01 sample (test=%s)", sample["test"])
                    writer.write(json_bytes({"ok": True, "time": saved["time"]}) + b"\n")
                await asyncio.wait_for(writer.drain(), timeout=5)
        except (ConnectionError, TimeoutError, ValueError):
            logging.debug("closed DTU connection after socket or frame error")
        finally:
            active -= 1
            writer.close()
            try:
                await asyncio.wait_for(writer.wait_closed(), timeout=5)
            except (ConnectionError, TimeoutError):
                logging.debug("DTU connection closed during cleanup")

    return receive


def load_offer(name, token, base):
    try:
        image = DownloadImage.load(Path(__file__).with_name(name), token, base)
    except FileNotFoundError:
        logging.info("OTA offer %s disabled (image absent)", name)
    except (OSError, ValueError) as error:
        logging.error("OTA offer %s disabled: %s", name, error)
    else:
        logging.info("OTA offer %s ready: %d bytes, CRC=%s", name, len(image.content), image.checksum)
        return image
    return None


async def serve(token, dtu_host, dtu_port, api_port, ota_admin="", state_dir=None):
    handover = Path(state_dir) / "telemetry-handover.json" if state_dir else None
    snapshot = json.loads(handover.read_text(encoding="utf-8")) if handover and handover.is_file() else None
    samples = Samples(**snapshot) if snapshot is not None else Samples()
    image = load_offer(OTA_DOWNLOAD_FILE, token, OTA_SLOT_A_BASE)
    remote_b = load_offer(OTA_REMOTE_B_FILE, token, OTA_SLOT_B_BASE)
    ota = None
    ab_release = None
    if ota_admin:
        if not state_dir or not ota_admin.isascii() or len(ota_admin) < 32 or ota_admin.encode() == token:
            raise ValueError("Configure a separate 32+ character OTA admin token and a state directory")
        ota = OtaConsole(Path(state_dir) / "ota.sqlite3", lambda source: load_ab_release(source, token))
    else:
        ab_release = AbRelease(Path(__file__).with_name(OTA_AB_RELEASE_FILE), token)
        ab_release.current()
    receive = make_receiver(samples, token, image, remote_b, ab_release, ota)
    async with await asyncio.start_server(
        receive, dtu_host, dtu_port, limit=MAX_FRAME_BYTES
    ) as receiver:
        with ThreadingHTTPServer(("127.0.0.1", api_port), GatewayApi) as api:
            api.samples = samples
            api.ota = ota
            api.ota_auth = f"Bearer {ota_admin}".encode("ascii") if ota else None
            if snapshot is not None:
                handover.unlink()
            worker = Thread(target=api.serve_forever, daemon=True)
            worker.start()
            logging.info(
                "DTU %s, app API %s", receiver.sockets[0].getsockname(), api.server_address
            )
            try:
                await receiver.serve_forever()
            finally:
                api.shutdown()
                worker.join()


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(message)s")
    key = os.environ.get("GATEWAY_DTU_TOKEN", "")
    if not key.isascii() or len(key) < 24:
        raise SystemExit("Set GATEWAY_DTU_TOKEN to a random ASCII token (24+ chars)")
    signal.signal(signal.SIGTERM, lambda _sig, _frame: signal.raise_signal(signal.SIGINT))
    try:
        asyncio.run(
            serve(
                key.encode("ascii"),
                os.environ.get("GATEWAY_DTU_HOST", "127.0.0.1"),
                int(os.environ.get("GATEWAY_DTU_PORT", "9000")),
                int(os.environ.get("GATEWAY_API_PORT", "8080")),
                os.environ.get("GATEWAY_OTA_ADMIN_TOKEN", ""),
                os.environ.get("STATE_DIRECTORY"),
            )
        )
    except KeyboardInterrupt:
        logging.info("gateway stopped")
