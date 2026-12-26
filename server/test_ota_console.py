from contextlib import ExitStack, closing
from hashlib import sha512
from http.client import HTTPConnection
from io import BytesIO
import json
import os
from pathlib import Path
import socket
import sqlite3
from struct import pack, pack_into
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
import unittest
from zipfile import ZipFile
from zlib import crc32

from gateway import OTA_SLOT_A_BASE, OTA_SLOT_B_BASE


def release_archive(version, restored_from=None):
    archive = BytesIO()
    with ZipFile(archive, "w") as output:
        for slot, base in (("A", OTA_SLOT_A_BASE), ("B", OTA_SLOT_B_BASE)):
            image = bytearray(672)
            pack_into("<II", image, 0, 0x20010000, base + 0x189)
            manifest = b"F407GW-OTA-SIG1\0" + pack("<III", base, len(image), version)
            output.writestr(f"gateway-ota-{slot}.pkg", manifest + sha512(image).digest() + bytes(64) + image)
        if restored_from is not None:
            output.writestr("release.json", json.dumps({"restored_from": restored_from}))
    return archive.getvalue()


class OtaFlowTest(unittest.TestCase):
    def test_registered_release_requires_dispatch_and_confirmed_boot(self):
        with TemporaryDirectory() as state, socket.socket() as api, socket.socket() as dtu, ExitStack() as cleanup:
            for reservation in (api, dtu):
                reservation.bind(("127.0.0.1", 0))
            api_port, dtu_port = api.getsockname()[1], dtu.getsockname()[1]
            api.close()
            dtu.close()
            token = "local-integration-test-token"
            admin = "local-integration-admin-token-32-chars"
            env = dict(os.environ, STATE_DIRECTORY=state, GATEWAY_DTU_TOKEN=token,
                       GATEWAY_OTA_ADMIN_TOKEN=admin, GATEWAY_DTU_HOST="127.0.0.1",
                       GATEWAY_DTU_PORT=str(dtu_port), GATEWAY_API_PORT=str(api_port))

            def http(path, body=None, authorized=False, *, headers=None, response_headers=None):
                headers = dict(headers or {})
                if authorized:
                    headers["Authorization"] = f"Bearer {admin}"
                conn = HTTPConnection("127.0.0.1", api_port, timeout=2)
                try:
                    conn.request("GET" if body is None else "POST", path, body, headers)
                    response = conn.getresponse()
                    if response_headers is not None:
                        response_headers.update(response.getheaders())
                    content = response.read()
                    return response.status, (json.loads(content)
                                             if response.getheader("Content-Type") == "application/json"
                                             else content)
                finally:
                    conn.close()

            def start_service():
                proc = subprocess.Popen([sys.executable, "-B", str(Path(__file__).with_name("gateway.py"))],
                                        env=env)
                cleanup.callback(stop_service, proc)
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline and proc.poll() is None:
                    try:
                        if http("/health")[0] == 200:
                            return proc
                    except ConnectionRefusedError:
                        time.sleep(.05)
                self.fail("Gateway failed to start")

            def stop_service(proc):
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=5)

            def admin_view():
                return http("/api/ota/console", authorized=True)[1]["data"]

            def app_view():
                return http("/api/ota/device")[1]["data"]

            def app_history():
                return http("/api/ota/device?history=1")[1]["data"]

            def request(sock, replies, **data):
                message = dict(device_id="gateway-01", token=token, **data)
                sock.sendall(json.dumps(message).encode() + b"\n")
                return replies.readline()

            with closing(sqlite3.connect(Path(state) / "ota.sqlite3")) as db, db:
                db.execute("CREATE TABLE releases (version INTEGER PRIMARY KEY, created_at TEXT NOT NULL, archive BLOB NOT NULL)")
                db.execute("INSERT INTO releases VALUES (?, ?, ?)", (15, "2026-01-01", release_archive(15)))
            proc = start_service()
            self.assertIn(b"api/ota/", http("/ota")[1])
            self.assertEqual(http("/api/ota/console")[0], 401)
            same_origin = {"Sec-Fetch-Site": "same-origin"}
            self.assertEqual(http("/api/ota/login", b"", True)[0], 403)
            self.assertEqual(http("/api/ota/login", b"", headers=same_origin)[0], 401)
            response_headers = {}
            self.assertEqual(http("/api/ota/login", b"", True, headers=same_origin,
                                  response_headers=response_headers)[0], 200)
            cookie = response_headers["Set-Cookie"]
            self.assertTrue(cookie.startswith("__Host-gateway-ota="))
            for attribute in ("Path=/", "Max-Age=2592000", "Secure", "HttpOnly", "SameSite=Strict"):
                self.assertIn(attribute, cookie.split("; ")[1:])
            session = {"Cookie": cookie.split(";", 1)[0]}
            self.assertEqual(http("/api/ota/console", headers=session)[0], 200)
            self.assertEqual(admin_view()["device_id"], "gateway-01")
            self.assertEqual(http("/api/ota/jobs", '{"version":16}', headers=session)[0], 403)
            self.assertEqual(http("/api/ota/stop", '{"id":1}', headers=session)[0], 403)
            self.assertEqual(http("/api/ota/logout", b"", headers=session)[0], 403)
            package = release_archive(16)
            self.assertEqual(http("/api/ota/releases", package)[0], 401)
            self.assertEqual(http("/api/ota/releases", b"invalid", True)[0], 400)
            self.assertEqual(http("/api/ota/releases", package, True)[1]["data"], {"version": 16})
            self.assertEqual(http("/api/ota/releases", package, True)[0], 200)
            self.assertIsNone(app_view())
            self.assertEqual(app_history(), {"device": None, "history": []})
            with socket.create_connection(("127.0.0.1", dtu_port), timeout=3) as sock, sock.makefile("rb") as replies:
                self.assertEqual(request(sock, replies, ab="A", run=15, v=15), b"OTA3 OFF\n")
                self.assertEqual(admin_view()["device_id"], "gateway-01")
                self.assertEqual(app_view()["version"], 15)
                self.assertEqual(http("/api/ota/jobs", '{"version":16}', headers=session | same_origin)[0], 200)
                self.assertEqual(http("/api/ota/jobs", '{"version":16}', True)[0], 409)
                manifest = request(sock, replies, ab="A", run=15, v=15)
                self.assertTrue(manifest.startswith(b"OTA3 META "))
                crc = manifest.split()[2].decode()
                self.assertTrue(request(sock, replies, ab="A", at=0, crc=crc, n=168, w=1).startswith(b"OTA3 00000000 "))
                self.assertTrue(request(sock, replies, ab="A", at=0, crc=crc, n=168, w=1).startswith(b"OTA3 00000000 "))
                self.assertTrue(request(sock, replies, ab="A", at=168, crc=crc, n=168, w=1).startswith(b"OTA3 000000a8 "))
                self.assertEqual(admin_view()["jobs"][0]["written"], 168)
                self.assertEqual(app_view()["version"], 15)

            stop_service(proc)
            proc = start_service()
            try:
                self.assertEqual(http("/api/ota/console", headers=session)[0], 200)
                self.assertEqual(http("/api/ota/logout", b"", headers=session | same_origin,
                                      response_headers=response_headers)[0], 200)
                self.assertIn("Max-Age=0", response_headers["Set-Cookie"])
                self.assertEqual(http("/api/ota/console", headers=session)[0], 401)
                http("/api/ota/login", b"", True, headers=same_origin, response_headers=response_headers)
                expired = {"Cookie": response_headers["Set-Cookie"].split(";", 1)[0]}
                self.assertEqual(http("/api/ota/console", headers=expired)[0], 200)
                with closing(sqlite3.connect(Path(state) / "ota.sqlite3")) as db, db:
                    db.execute("UPDATE sessions SET expires_at=0")
                self.assertEqual(http("/api/ota/console", headers=expired)[0], 401)
                self.assertEqual(admin_view()["jobs"][0]["written"], 168)
                with socket.create_connection(("127.0.0.1", dtu_port), timeout=3) as sock, sock.makefile("rb") as replies:
                    self.assertTrue(request(sock, replies, ab="A", at=504, crc=crc, n=168, w=1).startswith(b"OTA3 000001f8 "))
                    deadline = time.monotonic() + 2
                    while admin_view()["jobs"][0]["status"] != "confirming" and time.monotonic() < deadline:
                        time.sleep(.01)
                    self.assertEqual(admin_view()["jobs"][0]["status"], "confirming")
                    self.assertEqual(admin_view()["jobs"][0]["wire_bytes"], 4 * 248)
                    self.assertEqual(admin_view()["jobs"][0]["retransmit_bytes"], 168)
                    self.assertEqual(app_view()["version"], 15)
                    self.assertEqual(request(sock, replies, ab="B", run=16, v=16), b"OTA3 OFF\n")
                    self.assertEqual(admin_view()["jobs"][0]["status"], "succeeded")
                    self.assertEqual(admin_view()["jobs"][0]["written"], 672)
                    self.assertEqual(app_view()["version"], 16)
                    self.assertIsNotNone(app_view()["upgraded_at"])
                    self.assertEqual(http("/api/ota/jobs", '{"version":16}', True)[0], 409)
                    self.assertEqual(http("/api/ota/releases", release_archive(17), True)[0], 200)
                    self.assertEqual(http("/api/ota/jobs", '{"version":17}', True)[0], 200)
                    self.assertTrue(request(sock, replies, ab="B", run=16, v=16).startswith(b"OTA3 META "))
                    self.assertEqual(request(sock, replies, ab="B", run=16, v=17), b"OTA3 OFF\n")
                    self.assertEqual(admin_view()["jobs"][0]["status"], "failed")
                    self.assertEqual(app_view()["version"], 16)
                    self.assertEqual(http("/api/ota/releases", release_archive(18, 18), True)[0], 400)
                    recovery = release_archive(18, 15)
                    self.assertEqual(http("/api/ota/releases", recovery, True, headers=session)[1]["data"],
                                     {"version": 18, "restored_from": 15})
                    self.assertEqual(http("/api/ota/jobs", '{"version":15}', True)[0], 409)
                    self.assertEqual(http("/api/ota/jobs", '{"version":18}', True)[0], 200)
                    view = admin_view()
                    self.assertEqual(view["releases"][0]["restored_from"], 15)
                    self.assertIsNone(view["releases"][-1]["restored_from"])
                    self.assertEqual(view["jobs"][0]["restored_from"], 15)
                    self.assertTrue(request(sock, replies, ab="B", run=16, v=17).startswith(b"OTA3 META "))
                    self.assertEqual(request(sock, replies, ab="A", run=18, v=18), b"OTA3 OFF\n")
                    history = app_history()
                    self.assertEqual(history["device"], app_view())
                    self.assertEqual(
                        [(job["version"], job["slot"], job["status"]) for job in history["history"]],
                        [(18, "B", "succeeded"), (17, "B", "failed"), (16, "A", "succeeded")],
                    )
                    self.assertEqual(set(history["history"][0]), {
                        "version", "slot", "status", "updated_at",
                    })
                    claim = "/api/ota/recovery-claim"
                    recovery = "/api/ota/recovery"
                    builder = '{"versions":[15],"local_max":21}'
                    self.assertEqual(http(recovery, '{"version":15}', True)[0], 409)
                    self.assertEqual(http(claim, builder, headers=session | same_origin)[0], 401)
                    self.assertIsNone(http(claim, builder, True)[1]["data"])
                    self.assertEqual(admin_view()["recovery_versions"], [15])
                    self.assertEqual(http(recovery, '{"version":16}', True)[0], 409)
                    self.assertEqual(http(recovery, '{"version":15}', True)[0], 200)
                    self.assertEqual(http("/api/ota/jobs", '{"version":18}', True)[1]["code"],
                                     "RECOVERY_IN_PROGRESS")
                    assignment = http(claim, builder, True)[1]["data"]
                    self.assertEqual(assignment, {"id": 1, "source": 15, "version": 22})
                    self.assertIsNone(http(claim, builder, True)[1]["data"])
                    result = "/api/ota/recovery-result?id=1"
                    self.assertEqual(http(result, b"", True)[0], 200)
                    self.assertEqual(admin_view()["recovery"]["status"], "failed")
                    self.assertEqual(app_history(), history)
                    self.assertEqual(http(recovery, '{"version":15}', True)[0], 200)
                    assignment = http(claim, builder, True)[1]["data"]
                    self.assertEqual(assignment, {"id": 2, "source": 15, "version": 22})
                    package = release_archive(22, 15)
                    self.assertEqual(http(result, package, True)[0], 409)
                    result = "/api/ota/recovery-result?id=2"
                    self.assertEqual(http(result, release_archive(22, 16), True)[0], 400)
                    self.assertEqual(http(result, package, True)[0], 200)
                    self.assertEqual(admin_view()["recovery"]["status"], "dispatched")
                    self.assertEqual(admin_view()["jobs"][0]["restored_from"], 15)
                    self.assertTrue(request(sock, replies, ab="A", run=18, v=18).startswith(b"OTA3 META "))
                    self.assertEqual(request(sock, replies, ab="B", run=22, v=22), b"OTA3 OFF\n")
                    self.assertEqual(app_history()["history"][1:], history["history"])
                    self.assertEqual(app_history()["history"][0]["status"], "succeeded")
                    self.assertEqual(http("/api/ota/releases", release_archive(23), True)[0], 200)
                    self.assertEqual(http("/api/ota/jobs", '{"version":23}', True)[0], 200)
                    manifest = request(sock, replies, ab="A", run=22, v=22, diag=True)
                    self.assertTrue(manifest.startswith(b"OTA3 META "))
                    key = manifest.split()[4].decode()
                    self.assertEqual(len(key), 16)
                    for error in ("auth", "flash"):
                        self.assertEqual(request(sock, replies, ab="A", job=key, err=error, at=0),
                                         f"OTA3 ACK {key}\n".encode())
                    result = admin_view()["jobs"][0]
                    self.assertEqual((result["status"], result["error"]), ("failed", "auth"))
                    self.assertEqual(http("/api/ota/jobs", '{"version":23}', True)[0], 200)
                    new_key = request(sock, replies, ab="A", run=22, v=22, diag=True).split()[4].decode()
                    self.assertNotEqual(key, new_key)
                    self.assertEqual(request(sock, replies, ab="A", job=key, err="timeout", at=0),
                                     f"OTA3 ACK {key}\n".encode())
                    self.assertEqual(admin_view()["jobs"][0]["status"], "waiting")
                    self.assertEqual(request(sock, replies, ab="A", job=new_key, err="image", at=672),
                                     f"OTA3 ACK {new_key}\n".encode())
                    result = admin_view()["jobs"][0]
                    self.assertEqual((result["status"], result["error"], result["written"]),
                                     ("failed", "image", 672))
                    build = "/api/ota/build"
                    self.assertEqual(http("/api/ota/login", b"", True, headers=same_origin,
                                          response_headers=response_headers)[0], 200)
                    session = {"Cookie": response_headers["Set-Cookie"].split(";", 1)[0]}
                    self.assertEqual(http(build, "{}", headers=session)[0], 403)
                    self.assertEqual(http(build, "{}", True)[1]["code"], "BUILDER_OFFLINE")
                    local_builder = '{"versions":[],"local_max":25,"current":true}'
                    self.assertIsNone(http(claim, local_builder, True)[1]["data"])
                    before = admin_view()
                    self.assertTrue(before["builder_online"])
                    self.assertEqual(before["recovery_versions"], [])
                    self.assertEqual(http(build, "{}", headers=session | same_origin)[0], 200)
                    self.assertIsNone(http(claim, builder, True)[1]["data"])
                    assignment = http(claim, local_builder, True)[1]["data"]
                    self.assertEqual(assignment, {"id": 3, "source": 0, "version": 26})
                    result = "/api/ota/build-result"
                    complete = '{"id":3,"success":true}'
                    self.assertEqual(http(result, complete, headers=session | same_origin)[0], 401)
                    self.assertEqual(http("/api/ota/recovery-result?id=3", release_archive(26), True)[0], 400)
                    self.assertEqual(http(result, complete, True)[0], 200)
                    after = admin_view()
                    self.assertEqual(after["recovery"]["status"], "ready")
                    self.assertEqual(after["releases"], before["releases"])
                    self.assertEqual(after["jobs"], before["jobs"])
                    self.assertEqual(http("/api/ota/releases", release_archive(26), True)[0], 200)
                    self.assertEqual(admin_view()["jobs"], before["jobs"])
                    profiles = {"versions": [15], "local_max": 26, "current": True,
                                "projects": ["F407 网关", "实验工程"]}
                    self.assertIsNone(http(claim, json.dumps(profiles), True)[1]["data"])
                    self.assertEqual(admin_view()["builder_projects"], profiles["projects"])
                    self.assertEqual(admin_view()["recovery_versions"], [15])
                    for invalid in ({}, {"project": "../other"}):
                        self.assertEqual(http(build, json.dumps(invalid), True)[1]["code"], "INVALID_BUILD_PROJECT")
                    selected = json.dumps({"project": "实验工程"})
                    self.assertEqual(http(build, selected, True)[0], 200)
                    self.assertIsNone(http(claim, local_builder, True)[1]["data"])
                    assignment = http(claim, json.dumps(profiles), True)[1]["data"]
                    self.assertEqual(assignment, {"id": 4, "source": 0, "version": 27, "project": "实验工程"})
                    self.assertEqual(http(result, '{"id":4,"success":true}', True)[0], 200)
                    self.assertEqual(admin_view()["recovery"]["project"], "实验工程")
                    self.assertEqual(admin_view()["jobs"], before["jobs"])

                    settings = "/api/ota/settings"
                    sync = "/api/ota/settings-sync"
                    paths = {"project_root": "D:/新位置", "output_dir": "D:/发布包"}
                    change = json.dumps(dict(paths, project="实验工程"))
                    self.assertEqual(http(settings, change, True)[1]["code"], "BUILDER_OFFLINE")
                    old_paths = {"project_root": "D:/原位置", "output_dir": ""}
                    old_state = json.dumps({"profiles": {"实验工程": old_paths}})
                    self.assertEqual(http(sync, old_state, headers=session | same_origin)[0], 401)
                    self.assertIsNone(http(sync, old_state, True)[1]["data"])
                    self.assertEqual(http(settings, change, headers=session)[0], 403)
                    update = http(settings, change, headers=session | same_origin)[1]["data"]
                    self.assertEqual(http(build, selected, True)[1]["code"], "SETTINGS_PENDING")
                    self.assertEqual(http(sync, old_state, True)[1]["data"],
                                     dict(paths, project="实验工程", id=update["id"]))
                    report = {"profiles": {"实验工程": paths}, "result": dict(update, status="saved")}
                    self.assertEqual(http(sync, json.dumps(report), True)[0], 200)
                    view = admin_view()
                    self.assertEqual(view["project_settings"]["实验工程"], paths)
                    self.assertEqual(view["settings_update"], dict(update, status="saved"))
                    self.assertEqual(view["jobs"], before["jobs"])
            finally:
                stop_service(proc)
