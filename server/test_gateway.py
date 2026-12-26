import http.client
from datetime import datetime
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import time
import unittest

from gateway import METRIC_RANGES, Samples, decode_sample


class GatewayIntegrationTest(unittest.TestCase):
    def test_all_nonempty_metric_combinations(self):
        token = b"local-integration-test-token"
        all_metrics = dict(temperature=27.83, humidity=41.08, pressure_hpa=1007.6)
        keys = [key for key, _, _ in METRIC_RANGES]
        latest = Samples()
        for mask in range(1, 1 << len(keys)):
            selected = {key: all_metrics[key] for index, key in enumerate(keys) if mask & (1 << index)}
            payload = dict(device_id="gateway-01", token=token.decode(), **selected)
            decoded = decode_sample(json.dumps(payload).encode(), token)
            first = Samples().append(decoded)
            snapshot = latest.append(decoded)
            self.assertEqual(first["updated"], list(selected))
            self.assertEqual({key: first[key] for key in keys if key in first}, selected)
            self.assertEqual(snapshot["updated"], list(selected))
        for empty in ({}, dict.fromkeys(keys)):
            payload = dict(device_id="gateway-01", token=token.decode(), **empty)
            with self.assertRaisesRegex(ValueError, "no_metrics"):
                decode_sample(json.dumps(payload).encode(), token)

    def test_partial_live_sample_does_not_inherit_test_pressure(self):
        samples = Samples()
        samples.append({"test": True, "cached": False, "pressure_hpa": 1007.6})
        live = samples.append({"test": False, "cached": False, "temperature": 27.83})
        self.assertNotIn("pressure_hpa", live)

    def test_restart_handover_preserves_times_and_cached_metrics(self):
        original = Samples()
        original.append({"test": False, "cached": False, "pressure_hpa": 1007.6})
        original.append({"test": True, "cached": False, "humidity": 80})
        original.append({"test": False, "rs485": {"station": 1, "status": "timeout"}})
        restored = Samples(original.last(30), original.latest_rs485())
        self.assertEqual(restored.last(30), original.last(30))
        self.assertEqual(restored.latest_rs485(), original.latest_rs485())
        live = restored.append({"test": False, "cached": False, "temperature": 27.83})
        self.assertEqual(live["pressure_hpa"], 1007.6)
        self.assertNotIn("humidity", live)

    def test_tcp_sample_is_returned_by_app_api(self):
        with socket.socket() as api_reservation, socket.socket() as dtu_reservation:
            api_reservation.bind(("127.0.0.1", 0))
            dtu_reservation.bind(("127.0.0.1", 0))
            api_port = api_reservation.getsockname()[1]
            dtu_port = dtu_reservation.getsockname()[1]
        token = "local-integration-test-token"
        env = dict(
            os.environ,
            GATEWAY_DTU_TOKEN=token,
            GATEWAY_DTU_HOST="127.0.0.1",
            GATEWAY_DTU_PORT=str(dtu_port),
            GATEWAY_API_PORT=str(api_port),
        )
        with subprocess.Popen(
            [sys.executable, str(Path(__file__).with_name("gateway.py"))], env=env
        ) as service:
            self.addCleanup(self.stop_service, service)
            try:
                deadline = time.monotonic() + 5
                while True:
                    try:
                        self.assertEqual(self.get(api_port, "/health")[0], 200)
                        break
                    except ConnectionRefusedError:
                        if time.monotonic() >= deadline or service.poll() is not None:
                            raise
                        time.sleep(0.05)
                self.assertEqual(self.get(api_port, "/api/sensor/latest")[0], 204)
                sample = dict(
                    device_id="gateway-01", token=token, temperature=26.8,
                    humidity=57.3, pressure_hpa=1007.6, test=False,
                )
                with socket.create_connection(("127.0.0.1", dtu_port), timeout=5) as sock:
                    with sock.makefile("rb") as replies:
                        invalid = dict(sample, humidity=101)
                        sock.sendall(json.dumps(invalid).encode() + b"\n")
                        self.assertEqual(json.loads(replies.readline())["code"], "INVALID_SAMPLE")
                        probe = {"device_id": "gateway-01", "token": token, "ota_probe": 0}
                        for block, expected in enumerate((
                            b"OTA1 0 000102030405060708090a0b0c0d0e0f eb9a5860\n",
                            b"OTA1 1 101112131415161718191a1b1c1d1e1f 56558ccc\n",
                            b"OTA1 2 202122232425262728292a2b2c2d2e2f 4b74f779\n",
                        )):
                            probe["ota_probe"] = block
                            request = json.dumps(probe).encode() + b"\n"
                            sock.sendall(request[:11])
                            sock.sendall(request[11:] + request)
                            self.assertEqual(replies.readline(), expected)
                            self.assertEqual(replies.readline(), expected)
                        for bad_block in (-1, 3, True, "0"):
                            sock.sendall(json.dumps(dict(probe, ota_probe=bad_block)).encode() + b"\n")
                            self.assertEqual(json.loads(replies.readline())["code"], "INVALID_SAMPLE")
                        self.assertEqual(self.get(api_port, "/api/sensor/latest")[0], 204)
                        frame = json.dumps(sample).encode() + b"\r\n"
                        sock.sendall(frame[:12])
                        sock.sendall(frame[12:] + frame)
                        first = json.loads(replies.readline())
                        last = json.loads(replies.readline())
                        self.assertTrue(first["ok"])
                        self.assertTrue(last["ok"])
                with socket.create_connection(("127.0.0.1", dtu_port), timeout=5) as sock:
                    with sock.makefile("rb") as replies:
                        wrong_key = dict(sample, token="wrong")
                        sock.sendall(json.dumps(wrong_key).encode() + b"\n")
                        self.assertEqual(json.loads(replies.readline())["code"], "UNAUTHORIZED")
                status, latest = self.get(api_port, "/api/sensor/latest")
                self.assertEqual(status, 200)
                for field in ("temperature", "humidity", "pressure_hpa", "test"):
                    self.assertEqual(sample[field], latest["data"][field])
                self.assertEqual(last["time"], latest["data"]["time"])
                self.assertNotIn("token", latest["data"])
                _, history = self.get(api_port, "/api/sensor/history?limit=30")
                self.assertEqual(len(history["data"]), 2)
                self.assertEqual(self.get(api_port, "/api/sensor/history?limit=31")[0], 400)
                with socket.create_connection(("127.0.0.1", dtu_port), timeout=5) as sock:
                    with sock.makefile("rb") as replies:
                        partial = dict(sample, temperature=27.83, humidity=41.08, test=False)
                        del partial["pressure_hpa"]
                        for payload in (dict(partial, pressure_hpa=0), dict(partial, humidity=101)):
                            sock.sendall(json.dumps(payload).encode() + b"\n")
                            self.assertEqual(json.loads(replies.readline())["code"], "INVALID_SAMPLE")
                        for payload in (partial, dict(partial, pressure_hpa=None)):
                            sock.sendall(json.dumps(payload).encode() + b"\n")
                            accepted = json.loads(replies.readline())
                            self.assertTrue(accepted["ok"])
                status, latest = self.get(api_port, "/api/sensor/latest")
                self.assertEqual(status, 200)
                self.assertEqual(latest["data"]["temperature"], 27.83)
                self.assertEqual(latest["data"]["humidity"], 41.08)
                self.assertEqual(latest["data"]["time"], accepted["time"])
                self.assertFalse(latest["data"]["test"])
                self.assertEqual(latest["data"]["pressure_hpa"], 1007.6)
                self.assertEqual(latest["data"]["updated"], ["temperature", "humidity"])
                _, history = self.get(api_port, "/api/sensor/history?limit=30")
                self.assertEqual(len(history["data"]), 4)
                self.assertEqual(history["data"][1]["pressure_hpa"], 1007.6)
                self.assertEqual(history["data"][-1]["updated"], ["temperature", "humidity"])
                rs485_path = "/api/sensor/latest?source=rs485"
                self.assertEqual(self.get(api_port, rs485_path)[0], 204)
                with socket.create_connection(("127.0.0.1", dtu_port), timeout=5) as sock:
                    with sock.makefile("rb") as replies:
                        for point in (
                            dict(station=1, status="ok", raw=271, age_ms=30),
                            dict(station=1, status="timeout"),
                            dict(station=1, status="ok", raw=253, age_ms=25),
                        ):
                            payload = dict(device_id="gateway-01", token=token, rs485=point)
                            sock.sendall(json.dumps(payload).encode() + b"\n")
                            self.assertTrue(json.loads(replies.readline())["ok"])
                            code, rs485 = self.get(api_port, rs485_path)
                            self.assertEqual(code, 200)
                            self.assertEqual(rs485["data"]["station"], point["station"])
                            self.assertEqual(rs485["data"]["status"], point["status"])
                            self.assertEqual(rs485["data"]["raw"], point.get("raw"))
                            self.assertEqual(rs485["data"]["sampled_at"] is None, "raw" not in point)
                        for point in (
                            dict(station=1, status="ok", raw=True, age_ms=0),
                            dict(station=1, status="timeout", raw=253),
                        ):
                            payload["rs485"] = point
                            sock.sendall(json.dumps(payload).encode() + b"\n")
                            self.assertEqual(json.loads(replies.readline())["code"], "INVALID_SAMPLE")
                self.assertEqual(self.get(api_port, rs485_path)[1]["data"]["raw"], 253)
                self.assertEqual(self.get(api_port, "/api/sensor/latest")[1], latest)
                self.assertEqual(self.get(api_port, "/api/sensor/history?limit=30")[1], history)
                first_key = "e123456789abcdef00000001"
                next_key = "e123456789abcdef00000002"
                reboot_key = "d123456789abcdef00000001"
                # The initial connection disappears before the firmware reads its ACK.
                with socket.create_connection(("127.0.0.1", dtu_port), timeout=5) as sock:
                    first_queued = dict(sample, q=first_key, q_age=12000, temperature=23)
                    sock.sendall(json.dumps(first_queued).encode() + b"\n")
                with socket.create_connection(("127.0.0.1", dtu_port), timeout=5) as sock:
                    with sock.makefile("rb") as replies:
                        for queued in (first_queued, dict(first_queued, q_age=13000),
                                       dict(sample, q=next_key, q_age=9000, temperature=24),
                                       dict(sample, q=reboot_key, q_age=0, temperature=25)):
                            sock.sendall(json.dumps(queued).encode() + b"\n")
                            self.assertEqual(replies.readline(), f"TEL ACK {queued['q']}\n".encode())
                        invalid = dict(sample, q=reboot_key, q_age=-1)
                        sock.sendall(json.dumps(invalid).encode() + b"\n")
                        self.assertEqual(json.loads(replies.readline())["code"], "INVALID_SAMPLE")
                _, buffered = self.get(api_port, "/api/sensor/history?limit=30")
                received = buffered["data"][len(history["data"]):]
                self.assertEqual([entry["temperature"] for entry in received], [23, 24, 25])
                times = [datetime.fromisoformat(entry["time"]) for entry in received]
                self.assertEqual(times, sorted(times))
                self.assertAlmostEqual((times[2] - times[1]).total_seconds(), 9, delta=1)
            finally:
                self.stop_service(service)

    @staticmethod
    def get(port, path):
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
        try:
            conn.request("GET", path)
            response = conn.getresponse()
            body = response.read()
            return response.status, json.loads(body) if body else None
        finally:
            conn.close()

    @staticmethod
    def stop_service(service):
        if service.poll() is None:
            service.terminate()
            service.wait(timeout=5)


if __name__ == "__main__":
    unittest.main()
