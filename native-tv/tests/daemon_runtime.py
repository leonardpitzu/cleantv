"""Exercise startup, heartbeat permissions and graceful daemon shutdown."""
import gzip
import hashlib
import http.client
import io
import json
from http.server import BaseHTTPRequestHandler, HTTPServer
import os
from pathlib import Path
import signal
import shutil
import shlex
import socket
import stat
import struct
import subprocess
import sys
import threading
import tempfile
import tarfile
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen
import unittest

# The firmware update block's checks make luna and iptables calls of their own,
# which would land in the calls these tests record; tests/update_blocker.cpp
# covers them.
os.environ["TVWEB_UPDATE_BLOCK"] = "0"

# The version the daemon is built with, so a release bump does not touch the tests.
BUILT_VERSION = (Path(__file__).resolve().parents[1] / "VERSION").read_text().strip()


def unused_port_pair(excluded=()):
    excluded = set(excluded)
    # Keep server ports below the OS ephemeral-source range. CTest runs this
    # integration suite alongside HTTP clients, whose temporary source ports
    # can otherwise steal a just-probed ephemeral port before the fixture binds.
    base = 20000 + ((os.getpid() * 37) % 9000)
    for attempt in range(100):
        port = base + attempt * 2
        if port >= 65535 or port in excluded or port + 1 in excluded:
            continue
        first = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        second = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            first.bind(("127.0.0.1", port))
            second.bind(("127.0.0.1", port + 1))
            return port
        except OSError:
            pass
        finally:
            first.close()
            second.close()
    raise RuntimeError("could not reserve consecutive test ports")


def without_country_learning(calls):
    """Keep route assertions focused on their requested Luna operation."""
    return [call for call in calls
            if not (call.get("uri") == "com.webos.settingsservice/getSystemSettings" and
                    call.get("payload", {}).get("category") == "option" and
                    "smartServiceCountryCode2" in
                    call.get("payload", {}).get("keys", []))]


def app_install_ipk(app_id="com.example.app", version="1.2.3", with_service=True):
    def tar_gzip(entries):
        buffer = io.BytesIO()
        with tarfile.open(fileobj=buffer, mode="w:gz", format=tarfile.USTAR_FORMAT) as archive:
            for name, contents in entries:
                info = tarfile.TarInfo(name)
                if contents is None:
                    info.type = tarfile.DIRTYPE
                    archive.addfile(info)
                else:
                    info.size = len(contents)
                    archive.addfile(info, io.BytesIO(contents))
        return buffer.getvalue()

    control = tar_gzip([("./control", ("Package: %s\nVersion: %s\nArchitecture: all\n" % (app_id, version)).encode())])
    elf = bytearray(64)
    elf[:7] = b"\x7fELF\x01\x01\x01"
    elf[18:20] = struct.pack("<H", 40)
    appinfo = json.dumps({"id": app_id, "title": "Example", "version": version,
                          "icon": "icon.png"}).encode("utf-8")
    data = tar_gzip([
        ("./usr/", None),
        ("./usr/palm/applications/", None),
        ("./usr/palm/applications/%s/" % app_id, None),
        ("./usr/palm/applications/%s/bin/" % app_id, None),
        ("./usr/palm/applications/%s/appinfo.json" % app_id, appinfo),
        ("./usr/palm/applications/%s/bin/run" % app_id, bytes(elf)),
    ] + ([
        ("./usr/palm/services/", None),
        ("./usr/palm/services/%s.service/" % app_id, None),
        ("./usr/palm/services/%s.service/run" % app_id, bytes(elf)),
    ] if with_service else []))

    def ar_member(name, body):
        fields = [name + "/", "0", "0", "0", "100644", str(len(body))]
        widths = [16, 12, 6, 6, 8, 10]
        header = "".join(value.ljust(width) for value, width in zip(fields, widths)) + "`\n"
        encoded = header.encode("ascii")
        if len(encoded) != 60:
            raise AssertionError("invalid ar header length")
        return encoded + body + (b"\n" if len(body) % 2 else b"")

    return (b"!<arch>\n" + ar_member("debian-binary", b"2.0\n") +
            ar_member("control.tar.gz", control) + ar_member("data.tar.gz", data))


def probe_stand_in(folder, exit_code=0):
    """A stand-in for `cleantv-tv`: --probe prints the probe's JSON line and exits as `probe-exit` says."""
    folder = Path(folder)
    exit_file = folder / "probe-exit"
    exit_file.write_text("%d\n" % exit_code)
    client = folder / "cleantv-tv"
    client.write_text(
        "#!/bin/sh\n"
        "echo \"$@\" >> \"%s\"\n"
        "echo '{\"ok\":true,\"renderer\":\"Stand-in GPU\",\"maxTextureSize\":8192}'\n"
        "exit $(cat \"%s\")\n" % (folder / "probe-calls", exit_file))
    client.chmod(0o755)
    return client


def stage_client_stand_in(folder):
    """The dashboard app as a package stages it: the shipped manifest, installer and icons, with
    stand-ins for the client and a library, font and licence, as runtime_payload.py adds them."""
    folder = Path(folder)
    shutil.copytree(Path(__file__).resolve().parent.parent / "assets/dashboard-app", folder)
    for name, text in (("cleantv-tv", "#!/bin/sh\nexit 0\n"), ("libcurl.so.4", "curl"),
                       ("LICENSE-json-c.txt", "json-c"), ("runtime.json", "{}"),
                       ("assets/fonts/GoogleSansFlex-Regular.ttf", "font")):
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / name).write_text(text)
    (folder / "cleantv-tv").chmod(0o644)  # a Homebrew package's copies come out without the bit
    return folder


class DaemonRuntimeTests(unittest.TestCase):
    def test_help_and_runtime_lifecycle(self):
        binary = Path(sys.argv[1]).resolve()
        help_result = subprocess.run([str(binary), "--help"], capture_output=True, text=True, timeout=3)
        self.assertEqual(help_result.returncode, 0)
        self.assertIn("--heartbeat PATH", help_result.stdout)
        self.assertIn("--restore-adblock", help_result.stdout)

        with tempfile.TemporaryDirectory(prefix="cleantv-daemon-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            config.write_text(json.dumps({"port": 8177, "logging": {"level": "debug"}}))
            config.chmod(0o644)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat), "--workers", "2"],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            try:
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline and not heartbeat.exists() and process.poll() is None:
                    time.sleep(0.02)
                self.assertIsNone(process.poll(), "daemon exited before the first heartbeat")
                self.assertTrue(heartbeat.is_file(), "daemon did not write its heartbeat")
                self.assertEqual(stat.S_IMODE(heartbeat.stat().st_mode), 0o600)
                self.assertTrue(heartbeat.read_text().strip().isdigit())
                self.assertEqual(stat.S_IMODE(config.stat().st_mode), 0o600)
                process.send_signal(signal.SIGTERM)
                output, _ = process.communicate(timeout=5)
                self.assertEqual(process.returncode, 0, output)
                self.assertIn("port=8177", output)
                self.assertIn("HTTP engine=CivetWeb/1.16", output)
                self.assertIn("resident runtime stopped", output)
                # The start-up milestone, before the loop runs: milliseconds since main() began.
                self.assertRegex(output, r"startup: event loop running \d+ ms after main\(\)")
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=3)

    def test_invalid_worker_limit(self):
        binary = Path(sys.argv[1]).resolve()
        result = subprocess.run([str(binary), "--workers", "0"], capture_output=True,
                                text=True, timeout=3)
        self.assertEqual(result.returncode, 2)
        self.assertIn("between 1 and 64", result.stderr)

    def test_native_start_migrates_the_old_piccap_enabled_key(self):
        # Node's start-up migration is gone with Node: an old piccap.enabled is
        # saved as the PicCap Capture entity setting when the daemon starts.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        with tempfile.TemporaryDirectory(prefix="nativetv-piccap-migration-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            assets.mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": "migration-token",
                "piccap": {"enabled": False, "pollIntervalMs": 30000},
                "mqtt": {"host": "", "entities": {"disabled": ["mute"]}}}))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["TVWEB_PROXY_SECRET"] = "piccap-migration-secret-0123456789abcdef"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)
            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        urlopen(Request("http://127.0.0.1:%d/api/caps" % publicPort,
                                        headers={"Authorization": "Bearer migration-token"}),
                                timeout=2)
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                saved = json.loads(config.read_text())
                self.assertEqual(saved["piccap"], {"pollIntervalMs": 30000})
                self.assertEqual(saved["mqtt"]["entities"]["disabled"], ["mute", "piccap"])
                self.assertEqual(saved["token"], "migration-token")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)
    def test_native_piccap_control_gates_and_refreshes_state(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        token = "piccap-test-token"
        secret = "piccap-proxy-secret-0123456789abcdef"
        scenarios = [
            {"name": "missing-app", "mode": "piccap", "version": "4.4.3",
             "installed": False, "values": ["on"], "expected": [
                 {"ok": False, "error": "PicCap is not available"}], "calls": []},
            {"name": "webos-two", "mode": "piccap", "version": "2.2.3",
             "installed": True, "values": ["on"], "expected": [
                 {"ok": False, "error": "PicCap is not available"}], "calls": []},
            {"name": "missing-service", "mode": "piccap-unknown", "version": "4.4.3",
             "installed": True, "values": ["on"], "expected": [
                 {"ok": False, "error": "PicCap is not available"}], "calls": [
                     "org.webosbrew.piccap.service/status"]},
            {"name": "available", "mode": "piccap", "version": "4.4.3",
             "installed": True, "values": ["on", "OFF"], "expected": [
                 {"ok": True}, {"ok": True}], "calls": [
                     "org.webosbrew.piccap.service/status",
                     "org.webosbrew.piccap.service/start",
                     "org.webosbrew.piccap.service/status",
                     "org.webosbrew.piccap.service/status",
                     "org.webosbrew.piccap.service/stop",
                     "org.webosbrew.piccap.service/status"]},
        ]

        for scenario in scenarios:
            publicPort = unused_port_pair()
            nodePort = unused_port_pair((publicPort, publicPort + 1))
            with tempfile.TemporaryDirectory(prefix="nativetv-piccap-") as folder:
                root = Path(folder)
                app = root / "media/developer/apps/usr/palm/applications/org.webosbrew.piccap"
                if scenario["installed"]:
                    app.mkdir(parents=True)
                etc = root / "etc"
                etc.mkdir()
                (etc / "issue").write_text("webOS TV " + scenario["version"] + "\n")
                config = root / "config.json"
                heartbeat = root / "cleantv.beat"
                assets = root / "assets"
                assets.mkdir()
                details = root / "luna-details.jsonl"
                config.write_text(json.dumps({
                    "host": "127.0.0.1", "port": publicPort, "token": token,
                    "allowControl": True
                }))
                environment = os.environ.copy()
                environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
                environment["TVWEB_DATA_DIR"] = str(root)
                environment["TVWEB_PROXY_SECRET"] = secret
                environment["NATIVETV_FAKE_LUNA_MODE"] = scenario["mode"]
                environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
                process = subprocess.Popen(
                    [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                     "--workers", "4", "--listen", "--node-port", str(nodePort),
                     "--assets-root", str(assets), "--system-root", str(root)],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                    env=environment)

                def request(path, method="GET", body=None):
                    data = None if body is None else json.dumps(body).encode("utf-8")
                    headers = {"Authorization": "Bearer " + token}
                    if data is not None:
                        headers["Content-Type"] = "application/json"
                    req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                                  data=data, method=method, headers=headers)
                    try:
                        with urlopen(req, timeout=8) as response:
                            return response.status, response.read()
                    except HTTPError as error:
                        return error.code, error.read()

                try:
                    deadline = time.monotonic() + 8
                    ready = False
                    while time.monotonic() < deadline and process.poll() is None:
                        try:
                            request("/api/caps")
                            ready = True
                            break
                        except (OSError, URLError):
                            time.sleep(0.03)
                    if not ready:
                        if process.poll() is None:
                            process.send_signal(signal.SIGTERM)
                        output, _ = process.communicate(timeout=6)
                        self.fail("native daemon did not start:\n" + output[-4000:])

                    responses = []
                    for value in scenario["values"]:
                        status, body = request(
                            "/api/control", method="POST",
                            body={"action": "piccap", "value": value})
                        self.assertEqual(status, 200,
                                         scenario["name"] + ": " +
                                         body.decode("utf-8", "replace"))
                        responses.append(json.loads(body))
                    self.assertEqual(responses, scenario["expected"], scenario["name"])
                    recorded = ([json.loads(line)
                                 for line in details.read_text().splitlines()]
                                if details.exists() else [])
                    calls = [call["uri"] for call in without_country_learning(recorded)]
                    self.assertEqual(calls, scenario["calls"], scenario["name"])
                    if scenario["name"] == "available":
                        process.send_signal(signal.SIGTERM)
                        output, _ = process.communicate(timeout=6)
                        self.assertEqual(process.returncode, 0, output)
                        self.assertIn(
                            "command-policy: action=control.piccap.start result=success",
                            output)
                        self.assertIn(
                            "command-policy: action=control.piccap.stop result=success",
                            output)
                finally:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                        try:
                            process.communicate(timeout=6)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.wait(timeout=3)
    def test_native_hdmi_receiver_map_is_asked_until_configd_answers(self):
        # test-hdmi-map.js: no answer is asked again rather than remembered as no
        # map; an answer or a refusal is final.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        for behaviour, expectedAsks in (("silent", 2), ("refused", 1), ("answered", 1)):
            publicPort = unused_port_pair()
            nodePort = unused_port_pair((publicPort, publicPort + 1))
            token = "hdmi-map-token"
            with tempfile.TemporaryDirectory(prefix="nativetv-native-hdmi-map-") as folder:
                root = Path(folder)
                (root / "assets").mkdir()
                (root / "proc").mkdir()
                (root / "system").mkdir()
                (root / "config.json").write_text(json.dumps({
                    "host": "127.0.0.1", "port": publicPort, "token": token}))
                details = root / "luna-details"
                environment = os.environ.copy()
                environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
                environment["TVWEB_DATA_DIR"] = str(root / "data")
                environment["TVWEB_PROXY_SECRET"] = "hdmi-map-proxy-secret-0123456789abcdef"
                environment["NATIVETV_FAKE_HDMI_MAP"] = behaviour
                environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
                process = subprocess.Popen(
                    [str(binary), "--config", str(root / "config.json"),
                     "--heartbeat", str(root / "cleantv.beat"), "--workers", "4", "--listen",
                     "--node-port", str(nodePort), "--assets-root", str(root / "assets"),
                     "--proc-root", str(root / "proc"), "--system-root", str(root / "system")],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

                def request(path):
                    req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                                  headers={"Authorization": "Bearer " + token})
                    try:
                        with urlopen(req, timeout=20) as response:
                            return response.status, response.read()
                    except HTTPError as error:
                        return error.code, error.read()

                try:
                    deadline = time.monotonic() + 8
                    while time.monotonic() < deadline and process.poll() is None:
                        try:
                            request("/api/caps")
                            break
                        except (OSError, URLError):
                            time.sleep(0.03)
                    self.assertIsNone(process.poll(), "daemon exited early")
                    for _ in range(2):
                        status, body = request("/api/hdmi")
                        self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                    asks = len([line for line in details.read_text().splitlines()
                                if "inputMap." in line])
                    self.assertEqual(asks, expectedAsks, behaviour)
                finally:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                        try:
                            process.communicate(timeout=6)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.communicate(timeout=3)

    def test_native_oled_care_hours_come_from_the_panel_controller(self):
        # webOS 10.3.2 (B3) refuses the system property keys and answers the
        # panel controller only when the request says `subscribe`; without it
        # the hours fell back to a file that is hours behind.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "oled-panelcontroller-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-oled-pc-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            systemRoot = root / "system"
            pnwash = systemRoot / "mnt/lg/cmn_data/pnwash"
            assets.mkdir()
            pnwash.mkdir(parents=True)
            (pnwash / "autoOffRsLastTime").write_text("5731\n")
            (pnwash / "autoOffRsInterval").write_text("4\n")
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True}))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "oled-pc-proxy-secret-0123456789abcdef"
            environment["NATIVETV_FAKE_LUNA_MODE"] = "oled-panelcontroller"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              headers={"Authorization": "Bearer " + token})
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request("/api/caps")
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                status, body = request("/api/oledcare")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                result = json.loads(body)
                self.assertEqual(result["panelHours"], 5736,
                                 "34421 units from the panel controller, not the file's 5731 hours")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)

    def test_native_oled_care_does_not_read_a_blank_reply_as_off(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        token = "oled-blank-test-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-oled-blank-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            assets.mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token, "allowControl": True}))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["NATIVETV_FAKE_LUNA_MODE"] = "oled-care"
            environment["NATIVETV_FAKE_LUNA_BLANK_PROTECTIONS"] = "1"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--assets-root", str(assets)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

            def request(path):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              headers={"Authorization": "Bearer " + token})
                with urlopen(req, timeout=8) as response:
                    return response.status, response.read()

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request("/api/caps")
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                status, body = request("/api/oledcare")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                result = json.loads(body)
                # The TV answered returnValue true with no enable: neither protection is known, and
                # neither is off (a sweep through the TV's own screen once turned the real one off).
                self.assertIsNone(result["gsr"], result)
                self.assertIsNone(result["tpc"], result)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)

    def test_native_oled_care_keeps_a_change_only_if_it_lasts(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        token = "oled-blip-test-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-oled-blip-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            assets.mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token, "allowControl": True}))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["NATIVETV_FAKE_LUNA_MODE"] = "oled-care"
            environment["NATIVETV_FAKE_LUNA_GSR_BLIP"] = str(root / "gsr-asked")
            environment["TVWEB_OLED_CACHE_SECONDS"] = "0"
            environment["TVWEB_OLED_CONFIRM_MS"] = "50"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--assets-root", str(assets)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

            def request(path):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              headers={"Authorization": "Bearer " + token})
                with urlopen(req, timeout=8) as response:
                    return response.status, response.read()

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request("/api/caps")
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                first = json.loads(request("/api/oledcare")[1])
                self.assertTrue(first["gsr"], first)
                # The next question the TV answers "off", and the one after "on" again: LG's service
                # does that for a moment when an app starts. The reading must stay on.
                second = json.loads(request("/api/oledcare")[1])
                self.assertTrue(second["gsr"], second)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)

    def test_native_oled_care_read_route_preserves_legacy_projection(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "oled-care-test-token"
        secret = "oled-care-proxy-secret-0123456789abcdef"
        nodeRequests = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length)
                nodeRequests.append({"path": self.path, "body": body})
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-oled-care-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            procRoot = root / "proc"
            pnwash = systemRoot / "mnt/lg/cmn_data/pnwash"
            assets.mkdir()
            pnwash.mkdir(parents=True)
            (pnwash / "autoPnwashTime").write_text("800\n")
            (pnwash / "autoOffRsIntervalHomeMode").write_text("24\n")
            (pnwash / "autoJbInterval").write_text("2000\n")
            (pnwash / "completedOffRsCount").write_text("23\n")
            (pnwash / "completedJbCount").write_text("9\n")
            (pnwash / "failAlertCount").write_text("2\n")
            (pnwash / "socTpcStatus").write_text("0\n")
            (pnwash / "state").write_text("2\n")
            details = root / "luna-details.jsonl"
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "oled-care"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "8", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path, method="GET", body=None):
                data = None if body is None else json.dumps(body).encode("utf-8")
                headers = {"Authorization": "Bearer " + token}
                if data is not None:
                    headers["Content-Type"] = "application/json"
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              data=data, method=method, headers=headers)
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request("/api/caps")
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertTrue(ready, "native daemon did not start")

                status, body = request("/api/oledcare")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                result = json.loads(body)
                self.assertEqual(result["isOled"], True)
                self.assertEqual(result["available"], True)
                self.assertEqual(result["serviceControls"], True)
                self.assertEqual(result["writable"], True)
                self.assertEqual((result["gsr"], result["tpc"],
                                  result["gsrStressCount"]), (True, False, 17))
                self.assertEqual((result["screenShift"], result["logoDimming"]),
                                 ("on", "strong"))
                self.assertEqual((result["panelHours"], result["hoursUntilComp"],
                                  result["compInterval"]), (1000, 3, 4))
                self.assertEqual((result["hoursUntilRefresher"],
                                  result["refresherInterval"]), (1800, 2000))
                self.assertEqual((result["compStatus"], result["refresherStatus"],
                                  result["compCycles"], result["refresherCycles"],
                                  result["failureAlerts"]),
                                 ("Running", "Running", 23, 9, 2))
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual([call["uri"] for call in calls], [
                    "com.webos.service.tv.systemproperty/getSystemProperties",
                    "com.webos.service.tv.systemproperty/getSystemProperties",
                    "com.webos.service.tv.display/getClearPanelNoiseStatus",
                    "com.webos.service.oledepl/getGlobalStressReduction",
                    "com.webos.service.oledepl/getTemporalPeakControl",
                    "com.webos.service.settings/getSystemSettings"])
                self.assertEqual(nodeRequests, [],
                                 "available native panel data must not be proxied")

                status, body = request("/api/oledcare", "HEAD")
                self.assertEqual(status, 200)
                self.assertEqual(body, b"")
                recorded = [json.loads(line) for line in details.read_text().splitlines()]
                self.assertEqual(len(without_country_learning(recorded)), 6,
                                 "GET and HEAD share the 30-second panel cache")

                status, body = request("/api/control", "POST", {
                    "action": "refresherSchedule"})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True})
                status, body = request("/api/oledcare")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                recorded = [json.loads(line) for line in details.read_text().splitlines()]
                self.assertEqual(len(without_country_learning(recorded)), 13,
                                 "refresher writes invalidate the OLED care cache")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)

    def test_native_background_services_read_projection(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        token = "background-services-test-token"
        reservedPorts = set()

        def next_port():
            port = unused_port_pair(reservedPorts)
            reservedPorts.update((port, port + 1))
            return port

        with tempfile.TemporaryDirectory(prefix="nativetv-native-services-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            procRoot = root / "proc"
            dataRoot = root / "data"
            assets.mkdir()
            procRoot.mkdir()
            dataRoot.mkdir()
            (systemRoot / "bin").mkdir(parents=True)
            systemctl = systemRoot / "bin/systemctl"
            systemctlLog = root / "systemctl.log"
            systemctl.write_text(
                "#!/bin/sh\n"
                "echo \"$*\" >> \"" + str(systemctlLog) + "\"\n"
                "if [ \"$1\" = is-active ] && "
                "[ \"$2\" = com.webos.service.camera.service ]; then\n"
                "  echo active\n"
                "else\n"
                "  echo inactive\n"
                "  exit 0\n"
                "fi\n")
            systemctl.chmod(0o755)
            unitDirectory = systemRoot / "lib/systemd/system"
            unitDirectory.mkdir(parents=True)
            (unitDirectory / "com.webos.service.camera.service").write_text(
                "[Unit]\nExecStart=/usr/sbin/camera --service\n")
            cameraProgram = systemRoot / "usr/sbin/camera"
            cameraProgram.parent.mkdir(parents=True)
            cameraProgram.write_text("fixture\n")
            cameraProgram.chmod(0o755)
            mountLog = root / "mount.log"
            for utility in ("mount", "umount"):
                command = systemRoot / "bin" / utility
                command.write_text(
                    "#!/bin/sh\n"
                    "echo \"" + utility + " $*\" >> \"" + str(mountLog) + "\"\n"
                    "exit 0\n")
                command.chmod(0o755)
            program = systemRoot / "usr/sbin/admanager"
            program.parent.mkdir(parents=True, exist_ok=True)
            program.write_text("fixture\n")
            (dataRoot / "disabled_services.json").write_text(
                json.dumps(["camera", "alwaysready"]))
            (procRoot / "101").mkdir()
            (procRoot / "101/exe").symlink_to(program)
            publicPort = next_port()
            nodePort = next_port()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(dataRoot)
            environment["TVWEB_PROXY_SECRET"] = "background-services-proxy-secret-0123456789abcdef"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot),
                 "--proc-root", str(procRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path, method="GET"):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              method=method,
                              headers={"Authorization": "Bearer " + token})
                try:
                    with urlopen(req, timeout=12) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def toggle(id, disabled, origin=None):
                headers = {"Content-Type": "application/json",
                           "Authorization": "Bearer " + token}
                if origin is not None:
                    headers["Origin"] = origin
                req = Request("http://127.0.0.1:%d/api/services/toggle" % publicPort,
                              data=json.dumps({"id": id, "disabled": disabled}).encode(),
                              method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=12) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request("/api/caps")
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                if not ready:
                    if process.poll() is None:
                        process.kill()
                    output, _ = process.communicate(timeout=3)
                    self.fail("native service status daemon did not start: " + output)
                status, body = request("/api/services")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                result = json.loads(body)
                self.assertTrue(result["ok"])
                self.assertTrue(result["supported"])
                self.assertEqual([row["id"] for row in result["services"]],
                                 ["camera", "admanager"])
                camera, admanager = result["services"]
                self.assertEqual(camera["title"], "USB Camera Listener")
                self.assertEqual(camera["unit"], "com.webos.service.camera.service")
                self.assertTrue(camera["disabled"])
                self.assertTrue(camera["running"], "systemd status is included")
                self.assertTrue(admanager["running"], "on-demand process state is included")
                self.assertTrue(admanager["disabled"] is False)
                self.assertIsNone(admanager["unit"], "a service with no unit lists null, as the server does")
                status, body = request("/api/services", "HEAD")
                self.assertEqual(status, 200)
                self.assertEqual(body, b"")
                self.assertEqual(json.loads((dataRoot / "disabled_services.json").read_text()),
                                 ["camera", "alwaysready"],
                                 "a read must not mutate Node-owned service state")

                status, body = toggle("camera", False)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": True, "id": "camera", "disabled": False, "running": True})
                self.assertEqual(json.loads((dataRoot / "disabled_services.json").read_text()), [])
                self.assertIn("start com.webos.service.camera.service",
                              systemctlLog.read_text())

                status, body = toggle("camera", True)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": True, "id": "camera", "disabled": True, "running": False})
                self.assertEqual(json.loads((dataRoot / "disabled_services.json").read_text()),
                                 ["camera"])
                self.assertEqual((dataRoot / "service-off").stat().st_mode & 0o777, 0o755)
                bootHook = systemRoot / "var/lib/webosbrew/init.d/20-cleantv-services"
                self.assertTrue(bootHook.exists())
                self.assertIn("off \"/usr/sbin/camera\"", bootHook.read_text())
                self.assertIn("stop com.webos.service.camera.service", systemctlLog.read_text())
                self.assertIn("mount --bind", mountLog.read_text())

                mountTarget = str(cameraProgram)
                (procRoot / "mounts").write_text(
                    "/var/lib/cleantv/service-off " + mountTarget + " none rw 0 0\n")
                status, body = toggle("camera", False)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads((dataRoot / "disabled_services.json").read_text()), [])
                self.assertFalse(bootHook.exists())
                self.assertIn("umount " + mountTarget, mountLog.read_text())

                status, body = toggle("voiceconductor", True)
                self.assertEqual(status, 400)
                self.assertFalse(json.loads(body)["ok"])
                status, body = toggle("camera", True, "http://evil.example")
                self.assertEqual(status, 403)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)
    def test_native_privacy_read_projection_preserves_legacy_contract(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "privacy-read-test-token"
        secret = "privacy-read-proxy-secret-0123456789abcdef"
        nodeRequests = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                nodeRequests.append({"path": self.path, "body": self.rfile.read(length)})
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-privacy-read-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            procRoot = root / "proc"
            dataRoot = root / "data"
            assets.mkdir()
            procRoot.mkdir()
            dataRoot.mkdir()
            (systemRoot / "etc").mkdir(parents=True)
            (systemRoot / "etc/hosts").write_text("127.0.0.1 localhost\n")
            (systemRoot / "var/luna/preferences").mkdir(parents=True)
            # As on a TV: the flags sit under eulaStatus, beside the agreement list.
            (systemRoot / "var/luna/preferences/eula").write_text(json.dumps({
                "eulaInfo": {"eulaList": []},
                "eulaStatus": {
                    "acrAllowed": True, "acrAdAllowed": True,
                    "generalTermsAllowed": False, "voiceAllowed": True}
            }))
            licenseDirectory = systemRoot / "var/palm/license"
            licenseDirectory.mkdir(parents=True)
            (licenseDirectory / "eulaInfoNetwork.json").write_text(json.dumps({
                "eulaMappingList": {"eulaInfo": [
                    {"settingKey": "acrAllowed", "mandatory": ["acr-doc"]},
                    {"settingKey": "acrAdAllowed", "mandatory": ["acr-doc"]},
                    {"settingKey": "generalTermsAllowed", "mandatory": ["terms-doc"]}
                ]}
            }))
            serviceDirectory = systemRoot / "usr/share/dbus-1/system-services"
            serviceDirectory.mkdir(parents=True)
            for filename, serviceName, program in (
                    ("acr.service", "com.webos.service.acr", "/usr/sbin/acr2"),
                    ("admanager.service", "com.webos.service.admanager", "/usr/sbin/admanager"),
                    ("voice.service", "com.webos.service.voiceinput.sound",
                     "/usr/sbin/voiceinput.sound")):
                (serviceDirectory / filename).write_text(
                    "[D-BUS Service]\nName=%s\nType=dynamic\nExec=%s\n" %
                    (serviceName, program))
            details = root / "luna-details.jsonl"
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(dataRoot)
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "privacy-read"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot),
                 "--proc-root", str(procRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path, method="GET", payload=None):
                data = None if payload is None else json.dumps(payload).encode("utf-8")
                headers = {"Authorization": "Bearer " + token}
                if data is not None:
                    headers["Content-Type"] = "application/json"
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              data=data, method=method, headers=headers)
                try:
                    with urlopen(req, timeout=12) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request("/api/caps")
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertTrue(ready, "native daemon did not start")

                status, body = request("/api/privacy")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                result = json.loads(body)
                self.assertTrue(result["ok"])
                self.assertEqual(result["consentWritable"], True)
                self.assertEqual(result["consentGroups"][0], ["advertising", "Advertising"])
                known = {row["key"]: row for row in result["consent"]["known"]}
                self.assertEqual(known["acrAllowed"]["agreements"],
                                 ["Screen recognition agreement"])
                self.assertEqual(known["acrAllowed"]["sharesWith"],
                                 ["Ads based on what you watch"])
                self.assertEqual(known["voiceAllowed"]["enabled"], True)
                self.assertEqual(result["acr"]["stopped"], True)
                self.assertEqual(result["acr"]["captureState"], "stopped")
                self.assertEqual(result["acr"]["consentOn"], True)
                self.assertEqual(result["advertisingId"]["stopped"], True)
                self.assertEqual(result["advertisingId"]["limitTracking"], True)
                self.assertEqual(result["advertisingId"]["lmtKnown"], True)
                self.assertEqual(result["adblock"]["mode"], "off")
                self.assertGreater(result["adblock"]["count"], 0)
                self.assertGreater(result["adblock"]["adCount"], 0)
                self.assertEqual(result["tvUpdates"]["blocked"], False)
                self.assertEqual(result["simple"]["total"], 3)

                recorded = [json.loads(line) for line in details.read_text().splitlines()]
                routeCalls = without_country_learning(recorded)
                uris = [call["uri"] for call in routeCalls]
                self.assertFalse(any(uri.startswith("com.webos.service.acr/") or
                                     uri.startswith("com.webos.service.admanager/") or
                                     uri.startswith("com.webos.service.voiceinput.sound/")
                                     for uri in uris),
                                 "privacy reads must not wake on-demand LG services")
                callCount = len(routeCalls)
                status, body = request("/api/privacy", "HEAD")
                self.assertEqual(status, 200)
                self.assertEqual(body, b"")
                recorded = [json.loads(line) for line in details.read_text().splitlines()]
                self.assertEqual(len(without_country_learning(recorded)), callCount,
                                 "GET and HEAD share the privacy response cache")
                self.assertEqual(nodeRequests, [],
                                 "native privacy projection must not proxy to Node")

                (procRoot / "101").mkdir()
                (procRoot / "101/cmdline").write_bytes(b"/usr/sbin/acr2\0--dbus\0")
                (procRoot / "102").mkdir()
                (procRoot / "102/cmdline").write_bytes(b"/usr/sbin/admanager\0--dbus\0")
                status, body = request("/api/control", "POST", {
                    "action": "volume", "value": 22
                })
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body)["ok"], True)
                self.assertEqual(len(nodeRequests), 1,
                                 "a successful native control invalidates the local privacy cache")

                status, body = request("/api/privacy")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                active = json.loads(body)
                self.assertEqual(active["acr"]["running"], True)
                self.assertEqual(active["acr"]["active"], True)
                self.assertEqual(active["acr"]["capturing"], True)
                self.assertNotIn("stopped", active["acr"])
                self.assertEqual(active["advertisingId"]["available"], True)
                self.assertEqual(active["advertisingId"]["present"], True)
                self.assertNotIn("stopped", active["advertisingId"])
                recorded = [json.loads(line) for line in details.read_text().splitlines()]
                uris = [call["uri"] for call in without_country_learning(recorded)]
                self.assertIn("com.webos.service.acr/getACRSolutionStatus", uris)
                self.assertIn("com.webos.service.acr/getVideoCaptureStatus", uris)
                self.assertIn("com.webos.service.admanager/getAdid", uris)
                self.assertFalse(any(uri.startswith("com.webos.service.voiceinput.sound/")
                                     for uri in uris),
                                 "the microphone probe also leaves an idle dynamic service stopped")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)

    def test_native_consent_control_preserves_lg_agreement_rules(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "privacy-consent-test-token"
        secret = "privacy-consent-proxy-secret-0123456789abcdef"
        nodeRequests = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                nodeRequests.append({"path": self.path, "body": self.rfile.read(length)})
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-consent-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            licenseDirectory = systemRoot / "var/palm/license"
            assets.mkdir()
            licenseDirectory.mkdir(parents=True)
            (licenseDirectory / "eulaInfoNetwork.json").write_text(json.dumps({
                "eulaMappingList": {"eulaInfo": [
                    {"settingKey": "acrAllowed", "mandatory": ["acr-doc"]},
                    {"settingKey": "acrAdAllowed", "mandatory": ["acr-doc"]},
                    {"settingKey": "generalTermsAllowed", "mandatory": ["terms-doc"]}
                ]}
            }))
            details = root / "luna-details.jsonl"
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "privacy-consent"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)
            output = ""

            def request(path, body=None):
                data = None if body is None else json.dumps(body).encode("utf-8")
                headers = {"Authorization": "Bearer " + token}
                if data is not None:
                    headers["Content-Type"] = "application/json"
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              data=data, method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        with urlopen(Request(
                                "http://127.0.0.1:%d/api/caps" % publicPort,
                                headers={"Authorization": "Bearer " + token}),
                                timeout=1):
                            pass
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertTrue(ready, "native daemon did not start")

                status, body = request("/api/control", {
                    "action": "consent",
                    "value": {"key": "acrAllowed", "enabled": False}
                })
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": True, "key": "acrAllowed", "enabled": False,
                    "changed": True, "alsoChanged": 1
                })
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                consentCalls = [call for call in calls
                                if call["uri"].startswith("com.webos.settingsservice/")]
                self.assertEqual([call["uri"] for call in consentCalls], [
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/setSystemSettings",
                    "com.webos.settingsservice/getSystemSettings"
                ])
                write = consentCalls[2]["payload"]["settings"]
                self.assertEqual(write["eulaStatus"]["acrAllowed"], False)
                self.assertEqual(write["eulaStatus"]["acrAdAllowed"], False)
                self.assertEqual(write["eulaInfoNetwork"]["region"], "GB")
                accepted = {doc["id"]: doc["accepted"]
                            for doc in write["eulaInfoNetwork"]["eulaList"]}
                self.assertEqual(accepted, {"acr-doc": False, "other-doc": True})
                self.assertEqual(nodeRequests[-1]["path"], "/_internal/native-state",
                                 "successful consent writes invalidate Node's privacy cache")

                before = len(calls)
                status, body = request("/api/control", {
                    "action": "consent",
                    "value": {"key": "chpAllowed", "enabled": False}
                })
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": False,
                    "error": "chpAllowed is not changeable from here"
                })
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual(len(calls), before,
                                 "hidden LG Channels consent is rejected before Luna")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                try:
                    output, _ = process.communicate(timeout=6)
                except subprocess.TimeoutExpired:
                    process.kill()
                    output, _ = process.communicate(timeout=3)
                    self.fail("native daemon did not stop after SIGTERM:\n" + output[-4000:])
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)
            self.assertIn("command-policy: action=control.consent result=success", output)

    def test_native_acr_toggle_follows_binary_consents_and_fallback(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "privacy-acr-test-token"
        secret = "privacy-acr-proxy-secret-0123456789abcdef"
        nodeRequests = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                nodeRequests.append({"path": self.path, "body": self.rfile.read(length)})
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-acr-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            licenseDirectory = systemRoot / "var/palm/license"
            binaryDirectory = systemRoot / "usr/sbin"
            assets.mkdir()
            licenseDirectory.mkdir(parents=True)
            binaryDirectory.mkdir(parents=True)
            mapping = {
                "eulaMappingList": {"eulaInfo": [
                    {"settingKey": "acrAllowed", "mandatory": ["acr-doc"]},
                    {"settingKey": "acrOnAllowed", "mandatory": ["acr-doc"]},
                    {"settingKey": "acrAdAllowed", "mandatory": ["acr-doc"]}
                ]}
            }
            (licenseDirectory / "eulaInfoNetwork.json").write_text(json.dumps(mapping))
            acrBinary = binaryDirectory / "acr2"
            acrBinary.write_bytes(b"\x7fELF\0acrOnAllowed\0")
            details = root / "luna-details.jsonl"
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "privacy-acr"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)
            output = ""

            def request(value):
                data = json.dumps({"action": "acr", "value": value}).encode("utf-8")
                req = Request("http://127.0.0.1:%d/api/control" % publicPort,
                              data=data, method="POST", headers={
                                  "Authorization": "Bearer " + token,
                                  "Content-Type": "application/json"
                              })
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        with urlopen(Request(
                                "http://127.0.0.1:%d/api/caps" % publicPort,
                                headers={"Authorization": "Bearer " + token}),
                                timeout=1):
                            pass
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertTrue(ready, "native daemon did not start")

                status, body = request("on")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True, "alsoChanged": 0})
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual([call["uri"] for call in calls], [
                    "com.webos.service.settings/getSystemSettings",
                    "com.webos.service.settings/setSystemSettings",
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/setSystemSettings",
                    "com.webos.settingsservice/getSystemSettings"
                ])
                self.assertEqual(calls[1]["payload"], {
                    "category": "option", "settings": {"livePlus": "on"}
                })
                firstConsentWrite = calls[4]["payload"]["settings"]
                self.assertFalse(firstConsentWrite["eulaStatus"]["acrAllowed"])
                self.assertTrue(firstConsentWrite["eulaStatus"]["acrOnAllowed"])
                self.assertEqual(nodeRequests[0]["path"], "/_internal/native-state")

                # An unreadable/unrecognized acr2 binary retains the legacy fallback.
                acrBinary.write_bytes(b"\x7fELF\0unknownConsentSymbol\0")
                status, body = request(False)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True, "alsoChanged": 1})
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual([call["uri"] for call in calls[6:]], [
                    "com.webos.service.settings/getSystemSettings",
                    "com.webos.service.settings/setSystemSettings",
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/setSystemSettings",
                    "com.webos.settingsservice/getSystemSettings"
                ])
                self.assertEqual(calls[7]["payload"], {
                    "category": "option", "settings": {"livePlus": "off"}
                })
                secondConsentWrite = calls[10]["payload"]["settings"]
                self.assertFalse(secondConsentWrite["eulaStatus"]["acrAllowed"])
                self.assertFalse(secondConsentWrite["eulaStatus"]["acrOnAllowed"])
                self.assertFalse(secondConsentWrite["eulaStatus"]["acrAdAllowed"])
                self.assertEqual([item["path"] for item in nodeRequests], [
                    "/_internal/native-state", "/_internal/native-state"
                ])
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                try:
                    output, _ = process.communicate(timeout=6)
                except subprocess.TimeoutExpired:
                    process.kill()
                    output, _ = process.communicate(timeout=3)
                    self.fail("native daemon did not stop after SIGTERM:\n" + output[-4000:])
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)
            self.assertEqual(output.count(
                "command-policy: action=control.acr-live-plus result=success"), 2)
            self.assertEqual(output.count(
                "command-policy: action=control.consent result=success"), 2)

    def test_native_limit_ad_tracking_avoids_starting_dynamic_service(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "privacy-lmt-test-token"
        secret = "privacy-lmt-proxy-secret-0123456789abcdef"
        nodeRequests = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                nodeRequests.append({"path": self.path, "body": self.rfile.read(length)})
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-lmt-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            procRoot = root / "proc"
            serviceDirectory = systemRoot / "usr/share/dbus-1/system-services"
            assets.mkdir()
            serviceDirectory.mkdir(parents=True)
            (serviceDirectory / "admanager.service").write_text(
                "[D-BUS Service]\n"
                "Name=com.webos.service.admanager;\n"
                "Exec=/usr/sbin/admanager\n"
                "Type=dynamic\n")
            details = root / "luna-details.jsonl"
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "privacy-lmt"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(procRoot),
                 "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)
            output = ""

            def request(body):
                data = json.dumps(body).encode("utf-8")
                req = Request("http://127.0.0.1:%d/api/control" % publicPort,
                              data=data, method="POST", headers={
                                  "Authorization": "Bearer " + token,
                                  "Content-Type": "application/json"
                              })
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        with urlopen(Request(
                                "http://127.0.0.1:%d/api/caps" % publicPort,
                                headers={"Authorization": "Bearer " + token}),
                                timeout=1):
                            pass
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertTrue(ready, "native daemon did not start")

                status, body = request({
                    "action": "limitAdTracking", "value": True
                })
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True, "limitTracking": True})
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual([call["uri"] for call in calls], [
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/setSystemSettings",
                    "com.webos.settingsservice/getSystemSettings"
                ], "a stopped dynamic ad manager must never be queried and started")
                self.assertEqual(calls[1]["payload"], {
                    "category": "general", "settings": {"lmt": "on"}
                })

                blockedCalls = len(calls)
                status, body = request({"action": "clearAdCookies"})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": False,
                    "error": "LG’s advertising service is not running, and this would start it."
                })
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual(len(calls), blockedCalls,
                                 "clearing cookies must not start a stopped dynamic service")
                self.assertEqual(len(nodeRequests), 1,
                                 "a refused cookie clear does not invalidate successful state")

                (procRoot / "1234").mkdir(parents=True)
                (procRoot / "1234/cmdline").write_bytes(
                    b"/usr/sbin/admanager\0--dbus\0")
                status, body = request({
                    "action": "limitAdTracking", "value": "off"
                })
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True, "limitTracking": False})
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual([call["uri"] for call in calls[3:]], [
                    "com.webos.settingsservice/getSystemSettings",
                    "com.webos.settingsservice/setSystemSettings",
                    "com.webos.service.admanager/getAdid"
                ], "a running ad manager supplies the verified value apps receive")
                self.assertEqual(calls[4]["payload"], {
                    "category": "general", "settings": {"lmt": "off"}
                })
                status, body = request({"action": "clearAdCookies"})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True})
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual(calls[-1]["uri"],
                                 "com.webos.service.admanager/inactivateCookies")
                self.assertEqual(calls[-1]["payload"], {})
                self.assertEqual([item["path"] for item in nodeRequests], [
                    "/_internal/native-state", "/_internal/native-state",
                    "/_internal/native-state"
                ], "successful privacy changes clear Node's cached projection")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                try:
                    output, _ = process.communicate(timeout=6)
                except subprocess.TimeoutExpired:
                    process.kill()
                    output, _ = process.communicate(timeout=3)
                    self.fail("native daemon did not stop after SIGTERM:\n" + output[-4000:])
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)
            self.assertEqual(output.count(
                "command-policy: action=control.limit-ad-tracking result=success"), 2)
            self.assertEqual(output.count(
                "command-policy: action=control.clear-ad-cookies result=success"), 1)

    def test_native_reset_ad_id_avoids_starting_dynamic_service(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "privacy-reset-adid-test-token"
        secret = "privacy-reset-adid-proxy-secret-0123456789abcdef"
        nodeRequests = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                nodeRequests.append({"path": self.path, "body": self.rfile.read(length)})
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-reset-adid-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            procRoot = root / "proc"
            serviceDirectory = systemRoot / "usr/share/dbus-1/system-services"
            assets.mkdir()
            serviceDirectory.mkdir(parents=True)
            (serviceDirectory / "admanager.service").write_text(
                "[D-BUS Service]\n"
                "Name=com.webos.service.admanager;\n"
                "Exec=/usr/sbin/admanager\n"
                "Type=dynamic\n")
            details = root / "luna-details.jsonl"
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "privacy-reset-adid"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(procRoot),
                 "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)
            output = ""

            def request():
                req = Request("http://127.0.0.1:%d/api/control" % publicPort,
                              data=json.dumps({"action": "resetAdId"}).encode("utf-8"),
                              method="POST", headers={
                                  "Authorization": "Bearer " + token,
                                  "Content-Type": "application/json"
                              })
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        with urlopen(Request(
                                "http://127.0.0.1:%d/api/caps" % publicPort,
                                headers={"Authorization": "Bearer " + token}),
                                timeout=1):
                            pass
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertTrue(ready, "native daemon did not start")

                status, body = request()
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": False,
                    "error": "LG’s advertising service is not running, and this would start it."
                })
                startupCalls = ([json.loads(line) for line in details.read_text().splitlines()]
                                if details.exists() else [])
                self.assertFalse(any(call["uri"].startswith(
                    "com.webos.service.admanager/") for call in startupCalls),
                    "the stopped dynamic service must not be queried")

                (procRoot / "1234").mkdir(parents=True)
                (procRoot / "1234/cmdline").write_bytes(
                    b"/usr/sbin/admanager\0--dbus\0")
                status, body = request()
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True, "changed": True})
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual([call["uri"] for call in calls], [
                    "com.webos.service.admanager/getAdid",
                    "com.webos.service.admanager/resetIFA",
                    "com.webos.service.admanager/getAdid"
                ])
                self.assertEqual(calls[1]["payload"], {})
                self.assertEqual([item["path"] for item in nodeRequests], [
                    "/_internal/native-state"
                ], "a successful reset invalidates Node's cached privacy projection")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                try:
                    output, _ = process.communicate(timeout=6)
                except subprocess.TimeoutExpired:
                    process.kill()
                    output, _ = process.communicate(timeout=3)
                    self.fail("native daemon did not stop after SIGTERM:\n" + output[-4000:])
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)
            self.assertEqual(output.count(
                "command-policy: action=control.reset-ad-id result=success"), 1)

    def test_native_oled_protection_uses_sysprop_fallback(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "oled-sysprop-test-token"
        secret = "oled-sysprop-proxy-secret-0123456789abcdef"
        nodeRequests = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length)
                nodeRequests.append({"path": self.path, "body": body})
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-oled-sysprop-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            assets.mkdir()
            details = root / "luna-details.jsonl"
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "oled-sysprop"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path, method="GET", body=None):
                data = None if body is None else json.dumps(body).encode("utf-8")
                headers = {"Authorization": "Bearer " + token}
                if data is not None:
                    headers["Content-Type"] = "application/json"
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path),
                              data=data, method=method, headers=headers)
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request("/api/caps")
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                if not ready:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=6)
                    self.fail("native daemon did not start:\n" + output[-4000:])

                status, body = request("/api/control", "POST", {
                    "action": "oledProtection",
                    "value": {"key": "gsr", "enabled": True}})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                result = json.loads(body)
                self.assertTrue(result["ok"], result)
                self.assertEqual(result["state"]["gsr"], True)
                self.assertEqual(result["state"]["tpc"], True)
                calls = without_country_learning(
                    [json.loads(line) for line in details.read_text().splitlines()])
                self.assertEqual([call["uri"] for call in calls], [
                    "com.webos.service.oledepl/getGlobalStressReduction",
                    "com.webos.service.tv.systemproperty/getProperties",
                    "com.webos.service.tv.systemproperty/setProperties",
                    "com.webos.service.tv.systemproperty/getProperties"])
                self.assertEqual(calls[2]["payload"], {"OledGSR": "true"})
                self.assertEqual(calls[1]["payload"], {
                    "keys": ["OledTPC", "OledGSR"]})
                self.assertEqual(nodeRequests[-1]["path"], "/_internal/native-state")
                process.send_signal(signal.SIGTERM)
                output, _ = process.communicate(timeout=6)
                self.assertIn(
                    "command-policy: action=control.oled-protection result=success",
                    output)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=3)
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)

    def test_native_playback_controls_keep_media_and_input_contracts(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        scenarios = [
            ("media-controls", "MSE", "playback", "playPause", 119, True, 1, 0),
            ("media-controls", "external input", "media", "playpause", 207, False, 1, 0),
            ("media-acb-absent", "", "media", "playPause", 207, False, 1, 1),
            ("home-unavailable", "", "playback", "playPause", 207, False, 1, 1),
        ]
        for (mode, playerType, action, value, expectedCode, useNativeState,
             expectedAcbReads, expectedMediaReads) in scenarios:
            publicPort = unused_port_pair()
            nodePort = unused_port_pair((publicPort, publicPort + 1))
            token = "media-control-test-token"
            secret = "media-control-proxy-secret-0123456789abcdef"
            nodeRequests = []

            class NodeCaptureHandler(BaseHTTPRequestHandler):
                def do_POST(self):
                    length = int(self.headers.get("Content-Length", "0"))
                    body = self.rfile.read(length)
                    nodeRequests.append({
                        "path": self.path,
                        "body": body.decode("utf-8", "replace"),
                        "secret": self.headers.get("X-NativeTv-Proxy-Secret"),
                    })
                    self.send_response(204)
                    self.send_header("Content-Length", "0")
                    self.end_headers()

                def log_message(self, *_args):
                    pass

            node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
            nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
            nodeThread.start()

            with tempfile.TemporaryDirectory(prefix="nativetv-native-media-control-") as folder:
                root = Path(folder)
                config = root / "config.json"
                heartbeat = root / "cleantv.beat"
                assets = root / "assets"
                procRoot = root / "proc"
                systemRoot = root / "system"
                inputDir = systemRoot / "dev/input"
                details = root / "luna-details.jsonl"
                assets.mkdir()
                (procRoot / "bus/input").mkdir(parents=True)
                inputDir.mkdir(parents=True)
                (procRoot / "bus/input/devices").write_text(
                    'I: Bus=0003 Vendor=0000 Product=0000 Version=0000\n'
                    'N: Name="LGE RCU"\n'
                    'H: Handlers=kbd event7\n')
                eventPath = inputDir / "event7"
                eventPath.touch()
                config.write_text(json.dumps({
                    "host": "127.0.0.1", "port": publicPort, "token": token,
                    "allowControl": True
                }))
                environment = os.environ.copy()
                environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
                environment["TVWEB_DATA_DIR"] = str(root / "data")
                environment["TVWEB_PROXY_SECRET"] = secret
                environment["NATIVETV_FAKE_LUNA_MODE"] = mode
                environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
                environment["NATIVETV_FAKE_LUNA_PLAYER_TYPE"] = playerType
                if useNativeState:
                    environment["TVWEB_NATIVE_STATE"] = "1"
                else:
                    environment.pop("TVWEB_NATIVE_STATE", None)
                process = subprocess.Popen(
                    [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                     "--workers", "8", "--listen", "--node-port", str(nodePort),
                     "--assets-root", str(assets), "--proc-root", str(procRoot),
                     "--system-root", str(systemRoot)],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)
                try:
                    deadline = time.monotonic() + 8
                    ready = False
                    while time.monotonic() < deadline and process.poll() is None:
                        try:
                            request = Request(
                                "http://127.0.0.1:%d/api/caps" % publicPort,
                                headers={"Authorization": "Bearer " + token})
                            response = urlopen(request, timeout=1)
                            response.read()
                            ready = True
                            break
                        except (OSError, URLError):
                            time.sleep(0.03)
                    self.assertTrue(ready, "native daemon did not start")

                    if useNativeState:
                        mediaSnapshotReady = False
                        deadline = time.monotonic() + 5
                        while time.monotonic() < deadline:
                            mediaSnapshotReady = any(
                                call["path"] == "/_internal/native-state" and
                                json.loads(call["body"]).get("type") == "state" and
                                json.loads(call["body"]).get("group") == "media" and
                                json.loads(call["body"]).get("key") == "snapshot"
                                for call in nodeRequests)
                            if mediaSnapshotReady:
                                break
                            time.sleep(0.01)
                        self.assertTrue(mediaSnapshotReady,
                                        "managed state source did not publish media snapshot")

                    requestBody = json.dumps({"action": action, "value": value}).encode("utf-8")
                    request = Request(
                        "http://127.0.0.1:%d/api/control" % publicPort,
                        data=requestBody, method="POST",
                        headers={"Content-Type": "application/json",
                                 "Authorization": "Bearer " + token})
                    response = urlopen(request, timeout=8)
                    self.assertEqual(json.loads(response.read()), {"ok": True})

                    data = eventPath.read_bytes()
                    self.assertEqual(len(data), 64,
                                     "media key sends press/sync/release/sync input events")
                    self.assertEqual(struct.unpack_from("<HHI", data, 8),
                                     (1, expectedCode, 1))
                    self.assertEqual(struct.unpack_from("<HHI", data, 24), (0, 0, 0))
                    self.assertEqual(struct.unpack_from("<HHI", data, 40),
                                     (1, expectedCode, 0))
                    self.assertEqual(struct.unpack_from("<HHI", data, 56), (0, 0, 0))

                    calls = [json.loads(line) for line in details.read_text().splitlines()]
                    acbReads = [call for call in calls
                                if call["uri"] ==
                                "com.webos.service.acb/getForegroundAppInfo"]
                    self.assertEqual(len(acbReads), expectedAcbReads,
                                     "play/pause uses native state or reads fresh ACB state")
                    if useNativeState:
                        self.assertTrue(any(call["payload"].get("subscribe") is True
                                            for call in acbReads),
                                        "managed mode should use the live ACB subscription snapshot")
                    mediaReads = [call for call in calls
                                  if call["uri"] ==
                                  "com.webos.media/getForegroundAppInfo"]
                    self.assertEqual(len(mediaReads), expectedMediaReads,
                                     "missing ACB service uses the legacy media fallback")
                    invalidations = [
                        call for call in nodeRequests
                        if call["path"] == "/_internal/native-state" and
                        json.loads(call["body"]).get("type") == "invalidate" and
                        json.loads(call["body"]).get("group") == "control"]
                    self.assertEqual(len(invalidations), 1,
                                     "successful media keys invalidate the control cache")
                    self.assertEqual(invalidations[0]["secret"], secret)

                    before = list(data)
                    invalid = Request(
                        "http://127.0.0.1:%d/api/control" % publicPort,
                        data=b'{"action":"media","value":"Pause"}', method="POST",
                        headers={"Content-Type": "application/json",
                                 "Authorization": "Bearer " + token})
                    invalidResponse = urlopen(invalid, timeout=8)
                    self.assertEqual(json.loads(invalidResponse.read()), {"ok": False})
                    self.assertEqual(eventPath.read_bytes(), bytes(before),
                                     "unknown media keys must not write to the input device")
                    afterInvalidations = [
                        call for call in nodeRequests
                        if call["path"] == "/_internal/native-state" and
                        json.loads(call["body"]).get("type") == "invalidate" and
                        json.loads(call["body"]).get("group") == "control"]
                    self.assertEqual(len(afterInvalidations), len(invalidations),
                                     "failed media keys do not invalidate native state")

                    if mode == "home-unavailable":
                        home = Request(
                            "http://127.0.0.1:%d/api/control" % publicPort,
                            data=b'{"action":"rcu","value":"home"}',
                            method="POST",
                            headers={"Content-Type": "application/json",
                                     "Authorization": "Bearer " + token})
                        homeResponse = urlopen(home, timeout=8)
                        self.assertEqual(json.loads(homeResponse.read()), {"ok": True})
                        homeEvents = eventPath.read_bytes()
                        self.assertEqual(len(homeEvents), 64)
                        self.assertEqual(struct.unpack_from("<HHI", homeEvents, 8),
                                         (1, 125, 1))
                        self.assertEqual(struct.unpack_from("<HHI", homeEvents, 40),
                                         (1, 125, 0))
                        calls = [json.loads(line) for line in details.read_text().splitlines()]
                        appLaunches = [call for call in calls
                                       if call["uri"] ==
                                       "com.webos.applicationManager/launch"]
                        self.assertEqual(appLaunches[-1]["payload"],
                                         {"id": "com.webos.app.home"})

                    process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=6)
                    self.assertIn("command-policy: action=control.media-key result=success",
                                  output)
                    if mode == "home-unavailable":
                        self.assertIn("command-policy: action=control.remote-home-key result=success",
                                      output)
                finally:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                        try:
                            process.communicate(timeout=6)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            output, _ = process.communicate(timeout=3)
                            self.fail("native daemon did not stop after SIGTERM:\n" + output[-4000:])
                    node.shutdown()
                    node.server_close()
                    nodeThread.join(timeout=3)

    def test_native_remote_battery_gatt_scope_and_cache(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        scenarios = [
            ("webOS TV 9.2.0\n", True, False, None),
            ("webOS TV 9.2.0\n", True, True, None),
            ("webOS TV 5.5.0\n", False, False, None),
            ("webOS TV 4.4.3\n", False, False, 61),
        ]
        for issue, expectGatt, failDiscovery, deviceLevel in scenarios:
            publicPort = unused_port_pair()
            nodePort = unused_port_pair((publicPort, publicPort + 1))
            with tempfile.TemporaryDirectory(prefix="nativetv-native-remote-battery-") as folder:
                root = Path(folder)
                config = root / "config.json"
                heartbeat = root / "cleantv.beat"
                assets = root / "assets"
                systemRoot = root / "system"
                details = root / "luna-details.jsonl"
                assets.mkdir()
                (systemRoot / "etc").mkdir(parents=True)
                (systemRoot / "etc/issue").write_text(issue)
                config.write_text(json.dumps({
                    "host": "127.0.0.1", "port": publicPort, "token": "remote-battery-test"
                }))
                environment = os.environ.copy()
                environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
                environment["TVWEB_DATA_DIR"] = str(root / "data")
                environment["TVWEB_PROXY_SECRET"] = "remote-battery-proxy-secret-0123456789abcdef"
                environment["TVWEB_NATIVE_STATE"] = "1"
                environment["NATIVETV_FAKE_LUNA_MODE"] = "remote-battery"
                environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
                environment["NATIVETV_FAKE_LUNA_DISCOVER_FAIL"] = "1" if failDiscovery else "0"
                if deviceLevel is not None:
                    environment["NATIVETV_FAKE_LUNA_BATTERY_LEVEL"] = str(deviceLevel)
                else:
                    environment.pop("NATIVETV_FAKE_LUNA_BATTERY_LEVEL", None)
                process = subprocess.Popen(
                    [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                     "--workers", "8", "--listen", "--node-port", str(nodePort),
                     "--assets-root", str(assets), "--system-root", str(systemRoot)],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)
                try:
                    deadline = time.monotonic() + 12
                    ready = False
                    while time.monotonic() < deadline and process.poll() is None:
                        try:
                            response = urlopen("http://127.0.0.1:%d/api/caps" % publicPort,
                                               timeout=1)
                            response.read()
                            ready = True
                            break
                        except (OSError, URLError):
                            time.sleep(0.03)
                    self.assertTrue(ready, "native daemon did not start")

                    statePath = root / "data/remote-battery.json"
                    deadline = time.monotonic() + 12
                    while time.monotonic() < deadline:
                        records = ([json.loads(line) for line in details.read_text().splitlines()]
                                   if details.exists() else [])
                        deviceReads = sum(record["uri"] ==
                                          "com.webos.service.mrcu/getDeviceInfo"
                                          for record in records)
                        if expectGatt and failDiscovery:
                            if any(json.loads(line)["uri"].endswith("/gatt/disconnect")
                                   for line in details.read_text().splitlines()) if details.exists() else False:
                                break
                        elif statePath.exists() and (expectGatt or deviceLevel is not None):
                            saved = json.loads(statePath.read_text())
                            if saved.get("level") == (deviceLevel if deviceLevel is not None else 77):
                                break
                        elif not expectGatt and deviceReads >= 2:
                            break
                        time.sleep(0.05)
                    self.assertTrue(statePath.exists(), "native battery cache was not created")
                    saved = json.loads(statePath.read_text())
                    records = ([json.loads(line) for line in details.read_text().splitlines()]
                               if details.exists() else [])
                    calls = [record["uri"] for record in records]
                    output = ""
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                        try:
                            output, _ = process.communicate(timeout=6)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            output, _ = process.communicate(timeout=3)
                    self.assertEqual(any(uri.endswith("/gatt/connect") for uri in calls), expectGatt,
                                     "unexpected GATT path for %s: %r; cache=%r" %
                                     (issue.strip(), calls, saved) + "\n" + output[-4000:])
                    if expectGatt:
                        self.assertEqual(saved.get("level"), None if failDiscovery else 77,
                                         "battery result did not match the GATT scenario; cache=%r calls=%r" %
                                         (saved, calls))
                        self.assertEqual(saved.get("mac"),
                                         None if failDiscovery else "00:00:5e:00:53:02")
                        self.assertFalse(saved.get("lowStrength"))
                        self.assertIn("com.webos.service.bluetooth2/gatt/disconnect", calls)
                    elif deviceLevel is not None:
                        self.assertEqual(saved.get("level"), deviceLevel)
                        self.assertEqual(saved.get("mac"), "00:00:5e:00:53:02")
                        self.assertNotIn("com.webos.service.bluetooth2/gatt/connect", calls)
                    else:
                        self.assertNotIn("com.webos.service.bluetooth2/gatt/readCharacteristicValue",
                                         calls)
                finally:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                        try:
                            process.communicate(timeout=6)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            output, _ = process.communicate(timeout=3)
                            self.fail("native daemon did not stop after SIGTERM:\n" + output[-4000:])

    def test_native_power_controls_respect_allow_power(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "power-policy-test-token"
        secret = "power-policy-proxy-secret-0123456789abcdef"
        forwarded = []

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length)
                forwarded.append({"path": self.path, "body": body.decode("utf-8")})
                response = b'{"ok":true,"forwarded":true}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-power-policy-") as folder:
            root = Path(folder)
            config = root / "config.json"
            details = root / "luna-details.jsonl"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            assets.mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True, "allowPower": False
            }))
            environment = os.environ.copy()
            for key in ("TVWEB_NATIVE_STATE", "TVWEB_NATIVE_HISTORY",
                        "TVWEB_NATIVE_SCREENTIME"):
                environment.pop(key, None)
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_FAKE_LUNA_MODE"] = "quick-access"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)
            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request = Request(
                            "http://127.0.0.1:%d/api/caps" % publicPort,
                            headers={"Authorization": "Bearer " + token})
                        response = urlopen(request, timeout=1)
                        response.read()
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                if not ready:
                    self.fail("native daemon did not start")

                for action in ("powerOff", "powerOn"):
                    body = json.dumps({"action": action}).encode("utf-8")
                    request = Request(
                        "http://127.0.0.1:%d/api/control" % publicPort,
                        data=body, method="POST",
                        headers={"Content-Type": "application/json",
                                 "Authorization": "Bearer " + token})
                    with urlopen(request, timeout=5) as response:
                        result = json.loads(response.read().decode("utf-8"))
                    self.assertEqual(result, {
                        "ok": False, "error": "power actions disabled (set allowPower)"})
                    self.assertEqual(forwarded, [],
                                     "the refusal is the daemon's, not Node's")
                calls = ([json.loads(line) for line in details.read_text().splitlines()]
                         if details.exists() else [])
                self.assertFalse(any(call["uri"].endswith("/powerOff") for call in calls),
                                 "allowPower=false must block native power writes")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        output, _ = process.communicate(timeout=3)
                        self.fail("native daemon did not stop after SIGTERM:\n" + output[-4000:])
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)
    def test_supervised_daemon_exits_with_its_parent(self):
        binary = Path(sys.argv[1]).resolve()
        with tempfile.TemporaryDirectory(prefix="nativetv-supervised-daemon-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            pidfile = root / "daemon.pid"
            config.write_text(json.dumps({"port": 8177}))
            launch = (
                "import os, subprocess, sys, time\n"
                "env = os.environ.copy()\n"
                "env['TVWEB_SUPERVISED'] = '1'\n"
                "child = subprocess.Popen([sys.argv[1], '--config', sys.argv[2], "
                "'--heartbeat', sys.argv[3], '--workers', '2'], env=env, "
                "stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)\n"
                "deadline = time.monotonic() + 4\n"
                "while time.monotonic() < deadline and not os.path.exists(sys.argv[3]):\n"
                "    time.sleep(0.02)\n"
                "if not os.path.exists(sys.argv[3]):\n"
                "    child.kill()\n"
                "    sys.exit('daemon did not initialize before supervisor exit')\n"
                "open(sys.argv[4], 'w').write(str(child.pid))\n"
            )
            parent = subprocess.run([sys.executable, "-c", launch, str(binary),
                                     str(config), str(heartbeat), str(pidfile)],
                                    capture_output=True, text=True, timeout=5)
            self.assertEqual(parent.returncode, 0, parent.stderr)
            self.assertTrue(pidfile.is_file(), "supervisor did not record the daemon PID")
            daemonPid = int(pidfile.read_text())

            def daemonIsRunning():
                try:
                    state = subprocess.check_output(
                        ["ps", "-p", str(daemonPid), "-o", "stat=,command="],
                        stderr=subprocess.DEVNULL, text=True).strip()
                except subprocess.CalledProcessError:
                    return False
                fields = state.split(None, 1)
                return (len(fields) == 2 and not fields[0].startswith("Z") and
                        "cleantv-daemon" in fields[1])

            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and daemonIsRunning():
                time.sleep(0.05)
            if daemonIsRunning():
                try:
                    os.kill(daemonPid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                self.fail("supervised daemon stayed alive after its parent exited")
    def test_native_dashboard_settings_write_and_restart(self):
        binary = Path(sys.argv[1]).resolve()
        secret = "dashboard-settings-proxy-secret-0123456789"
        restartRequests = []
        restartState = {"busy": True}

        class RestartCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                self.rfile.read(int(self.headers.get("Content-Length", "0")))
                restartRequests.append({
                    "path": self.path,
                    "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                    "peer": self.headers.get("X-NativeTv-Original-Remote"),
                })
                if self.path == "/_internal/restart?check=1":
                    status = 409 if restartState["busy"] else 200
                    response = ({"ok": False, "error": "an install is in progress"}
                                if restartState["busy"] else {"ok": True})
                elif self.path == "/_internal/restart":
                    status, response = 200, {"ok": True, "restarting": True}
                else:
                    status, response = 404, {"ok": False}
                payload = json.dumps(response).encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

            def log_message(self, *_args):
                pass

        port = unused_port_pair()
        nodePort = unused_port_pair((port, port + 1))
        node = HTTPServer(("127.0.0.1", nodePort), RestartCaptureHandler)
        thread = threading.Thread(target=node.serve_forever, daemon=True)
        thread.start()
        with tempfile.TemporaryDirectory(prefix="nativetv-dashboard-settings-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            assets.mkdir()
            original = {
                "host": "127.0.0.1", "port": port, "allowControl": True,
                "allowPower": False, "token": "route-token", "preserved": {"key": 7},
                "mqtt": {"host": "old-broker", "password": "keep-secret", "legacy": True},
                "device": {"legacy": "keep-device"}
            }
            config.write_text(json.dumps(original))
            environment = os.environ.copy()
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["TVWEB_DATA_DIR"] = str(root)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets)], stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, text=True, env=environment)
            try:
                deadline = time.monotonic() + 6
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        urlopen("http://127.0.0.1:%d/api/caps" % port, timeout=1).read()
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.02)
                self.assertTrue(ready, "native front door did not start for dashboard settings")

                url = "http://127.0.0.1:%d/api/settings" % port
                headers = {"Content-Type": "application/json",
                           "Authorization": "Bearer route-token"}
                body = json.dumps({
                    "mqtt": {"enabled": True, "host": " broker.local ",
                             "port": "8883tail", "tls": True,
                             "tlsRejectUnauthorized": False, "username": " user ",
                             "topicPrefix": " livingroom ", "discoveryPrefix": "homeassistant",
                             "telemetryIntervalMs": "20000ms",
                             "entities": {"controls": False, "disabled": ["cpu.temp", "bad/id"]}},
                    "device": {"id": " living_room ", "name": " Living Room "},
                    "iconServer": True, "host": "0.0.0.0", "port": 1,
                    "allowControl": False, "token": "attacker"
                }).encode("utf-8")

                def post(data, extra=None):
                    requestHeaders = dict(headers)
                    if extra:
                        requestHeaders.update(extra)
                    request = Request(url, data=data, headers=requestHeaders, method="POST")
                    try:
                        with urlopen(request, timeout=5) as response:
                            return response.status, response.read()
                    except HTTPError as error:
                        return error.code, error.read()

                # A loopback peer is the TV and bypasses token auth by design,
                # matching Node; remote token enforcement is covered by the
                # native HTTP unit tests.
                status, _ = post(body, {"Origin": "http://attacker.example"})
                self.assertEqual(status, 403)
                self.assertEqual(restartRequests, [], "auth/CSRF refusals must not reach Node")
                status, response = post(body)
                self.assertEqual(status, 409, response.decode("utf-8", "replace"))
                self.assertEqual(json.loads(config.read_text()), original,
                                 "install preflight must occur before config write")
                self.assertEqual([item["path"] for item in restartRequests],
                                 ["/_internal/restart?check=1"])

                invalid = json.dumps({"mqtt": {"enabled": True},
                                      "device": {"id": "bad id"}}).encode("utf-8")
                status, response = post(invalid)
                self.assertEqual(status, 400, response.decode("utf-8", "replace"))
                self.assertEqual(len(restartRequests), 1,
                                 "invalid settings must be rejected before restart preflight")

                restartState["busy"] = False
                status, response = post(body)
                self.assertEqual(status, 200, response.decode("utf-8", "replace"))
                self.assertEqual(json.loads(response), {"ok": True, "restarting": True})
                saved = json.loads(config.read_text())
                self.assertEqual(saved["preserved"], {"key": 7})
                self.assertEqual(saved["host"], "127.0.0.1")
                self.assertEqual(saved["port"], port)
                self.assertTrue(saved["allowControl"])
                self.assertFalse(saved["allowPower"])
                self.assertEqual(saved["token"], "route-token")
                self.assertEqual(saved["mqtt"]["host"], "broker.local")
                self.assertEqual(saved["mqtt"]["port"], 8883)
                self.assertEqual(saved["mqtt"]["password"], "keep-secret")
                self.assertTrue(saved["mqtt"]["legacy"])
                self.assertEqual(saved["device"]["id"], "living_room")
                self.assertEqual(saved["device"]["legacy"], "keep-device")
                self.assertTrue(saved["iconServer"])
                self.assertEqual(stat.S_IMODE(config.stat().st_mode), 0o600)
                self.assertEqual([item["path"] for item in restartRequests], [
                    "/_internal/restart?check=1", "/_internal/restart?check=1",
                    "/_internal/restart"])
                self.assertTrue(all(item["secret"] == secret and item["peer"] is None
                                    for item in restartRequests))
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    process.communicate(timeout=5)
        node.shutdown()
        node.server_close()
        thread.join(timeout=2)

    def test_native_dashboard_settings_read_projection(self):
        binary = Path(sys.argv[1]).resolve()
        secret = "dashboard-settings-read-secret-0123456789"
        contextRequests = []
        forwardedGets = []
        state = {"fail": False}
        context = {
            "status": {
                "state": "connected", "broker": "broker.local:8883",
                "tls": True, "detail": "", "forMs": 1234,
                "lastPublishMs": 567, "latencyMs": 42
            },
            "categories": [{"id": "controls", "name": "Controls & Media"}],
            "entityCatalogue": [{"id": "switch.living_room", "type": "switch",
                                 "name": "Living Room", "cat": "controls"}]
        }

        class SettingsContextHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length)
                contextRequests.append({
                    "path": self.path,
                    "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                    "peer": self.headers.get("X-NativeTv-Original-Remote"),
                    "body": body,
                })
                if self.path != "/_internal/settings-context":
                    payload = b'{"ok":false,"error":"not found"}'
                    self.send_response(404)
                elif state["fail"]:
                    payload = b'{"ok":false,"error":"unavailable"}'
                    self.send_response(500)
                else:
                    payload = json.dumps(context).encode("utf-8")
                    self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

            def do_GET(self):
                forwardedGets.append(self.path)
                payload = b'{"ok":true,"fallback":true}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

            def log_message(self, *_args):
                pass

        port = unused_port_pair()
        nodePort = unused_port_pair((port, port + 1, port + 2))
        node = HTTPServer(("127.0.0.1", nodePort), SettingsContextHandler)
        thread = threading.Thread(target=node.serve_forever, daemon=True)
        thread.start()
        with tempfile.TemporaryDirectory(prefix="nativetv-dashboard-settings-read-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            assets.mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": port, "allowControl": True,
                "token": "settings-read-token", "iconServer": True,
                "mqtt": {
                    "enabled": True, "host": "broker.local", "port": 8883,
                    "tls": True, "tlsRejectUnauthorized": False,
                    "username": "mqtt-user", "password": "keep-secret",
                    "topicPrefix": "livingroom", "discoveryPrefix": "ha",
                    "telemetryIntervalMs": 0,
                    "entities": {"controls": False, "oled": True,
                                 "disabled": ["cpu.temp", "bad/id"]}
                },
                "device": {"id": "living_room", "name": "Living Room"}
            }))
            environment = os.environ.copy()
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["TVWEB_DATA_DIR"] = str(root)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets)], stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, text=True, env=environment)
            try:
                deadline = time.monotonic() + 6
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        urlopen("http://127.0.0.1:%d/api/caps" % port, timeout=1).read()
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.02)
                if not ready:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=5)
                    self.fail("native front door did not start for dashboard settings read:\n" +
                              output[-4000:])

                url = "http://127.0.0.1:%d/api/settings" % port
                request = Request(url, headers={
                    "Authorization": "Bearer settings-read-token",
                    "Connection": "close"})
                with urlopen(request, timeout=5) as response:
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.headers.get("Content-Type"), "application/json")
                    self.assertEqual(response.headers.get("Cache-Control"), "no-store")
                    self.assertEqual(response.headers.get("X-Content-Type-Options"), "nosniff")
                    self.assertEqual(response.headers.get("Referrer-Policy"), "no-referrer")
                    settings = json.loads(response.read().decode("utf-8"))

                self.assertEqual(settings["ok"], True)
                self.assertEqual(settings["writable"], True)
                self.assertEqual(settings["configFile"], str(config))
                self.assertEqual(settings["iconServer"], True)
                self.assertEqual(settings["device"],
                                 {"id": "living_room", "name": "Living Room"})
                self.assertEqual(settings["status"], context["status"])
                mqtt = settings["mqtt"]
                self.assertEqual(mqtt["enabled"], True)
                self.assertEqual(mqtt["host"], "broker.local")
                self.assertEqual(mqtt["port"], 8883)
                self.assertEqual(mqtt["tls"], True)
                self.assertEqual(mqtt["tlsRejectUnauthorized"], False)
                self.assertEqual(mqtt["username"], "mqtt-user")
                self.assertEqual(mqtt["passwordSet"], True)
                self.assertNotIn("password", mqtt)
                self.assertEqual(mqtt["topicPrefix"], "livingroom")
                self.assertEqual(mqtt["discoveryPrefix"], "ha")
                self.assertEqual(mqtt["telemetryIntervalMs"], 30000, "the server's default")
                self.assertEqual(mqtt["entities"], {
                    "controls": False, "oled": True, "video": True,
                    "system": True, "diagnostics": True,
                    "disabled": ["cpu.temp", "bad/id"]
                })
                categories = mqtt["categories"]
                self.assertEqual([item["id"] for item in categories], [
                    "controls", "oled", "video", "system", "diagnostics"])
                self.assertEqual(categories[0]["name"], "Controls & Media")
                catalogue = mqtt["entityCatalogue"]
                self.assertEqual(len(catalogue), 113)
                self.assertEqual(catalogue[0], {
                    "id": "display_panel", "type": "switch",
                    "name": "Display Panel", "cat": "controls"})
                self.assertEqual(catalogue[-1], {
                    "id": "smart_tips_in_settings", "type": "switch",
                    "name": "Smart Tips in Settings", "cat": "diagnostics"})
                self.assertEqual(len(contextRequests), 1)
                self.assertEqual(contextRequests[0]["path"], "/_internal/settings-context")
                self.assertEqual(contextRequests[0]["secret"], secret)
                self.assertIsNone(contextRequests[0]["peer"])
                self.assertEqual(contextRequests[0]["body"], b"")
                self.assertEqual(forwardedGets, [])

                state["fail"] = True
                with urlopen(request, timeout=5) as response:
                    self.assertEqual(response.status, 200)
                    self.assertEqual(json.loads(response.read().decode("utf-8")),
                                     {"ok": True, "fallback": True})
                self.assertEqual(forwardedGets, ["/api/settings"])
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    # CivetWeb may take several seconds to stop its public,
                    # handoff and icon listeners after the final request.
                    process.communicate(timeout=10)
        node.shutdown()
        node.server_close()
        thread.join(timeout=2)
    def test_native_display_version_shows_matching_build_metadata(self):
        # test-version.js: the version shown carries the git build metadata
        # deploy.sh wrote, only when it names the running version and a plain commit.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        version = Path(__file__).resolve().parent.parent.joinpath("VERSION").read_text().strip()
        token = "display-version-token"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        with tempfile.TemporaryDirectory(prefix="nativetv-display-version-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            assets.mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token, "allowControl": True}))
            environment = os.environ.copy()
            environment["TVWEB_PROXY_SECRET"] = "display-version-secret-0123456789abcdef"
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["TVWEB_NODE_FREE"] = "1"
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets)], stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, text=True, env=environment)
            try:
                def shown():
                    request = Request("http://127.0.0.1:%d/api/update" % publicPort,
                                      headers={"Authorization": "Bearer " + token})
                    with urlopen(request, timeout=10) as response:
                        return json.loads(response.read().decode("utf-8"))["version"]

                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        urlopen("http://127.0.0.1:%d/api/caps" % publicPort, timeout=2).read()
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                build = root / "build.json"
                self.assertEqual(shown(), version)
                build.write_text(json.dumps({"version": version, "commit": "55e51e5", "dirty": False}))
                self.assertEqual(shown(), version + "+55e51e5")
                build.write_text(json.dumps({"version": version, "commit": "55e51e5", "dirty": True}))
                self.assertEqual(shown(), version + "+55e51e5.dirty")
                build.write_text(json.dumps({"version": "0.0.1", "commit": "55e51e5", "dirty": True}))
                self.assertEqual(shown(), version, "metadata from another version is stale")
                build.write_text(json.dumps({"version": version, "commit": "../bad"}))
                self.assertEqual(shown(), version, "a commit that is not hex is not shown")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)
    def test_front_door_auth_proxy_and_shutdown(self):
        binary = Path(sys.argv[1]).resolve()
        sourceAssets = Path(__file__).resolve().parents[1] / "web"
        secret = "runtime-proxy-secret-for-tests-0123456789abcdef"
        observed = []
        handoffObserved = []
        nowMs = int(time.time() * 1000)
        nowHour = time.strftime("%Y-%m-%dT%H", time.gmtime(nowMs / 1000))
        historyOverlay = {
            "enabled": True, "running": True, "readPersisted": True,
            "current": "hdmi2", "clockSet": True,
            "hours": {nowHour: {"netflix": 450, "hdmi2": 120}},
            "titles": {"netflix": "Netflix", "hdmi2": "PlayStation"}
        }

        class CaptureHandler(BaseHTTPRequestHandler):
            def send_capture(self, item, response_payload=None):
                observed.append(item)
                payload = json.dumps(observed[-1] if response_payload is None
                                     else response_payload).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

            def do_GET(self):
                self.send_capture({
                    "path": self.path,
                    "peer": self.headers.get("X-NativeTv-Original-Remote", ""),
                    "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                })

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length).decode("utf-8")
                if self.path == "/_internal/reload-config":
                    return self.send_capture({
                        "path": self.path,
                        "peer": self.headers.get("X-NativeTv-Original-Remote", ""),
                        "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                        "body": body,
                    }, {"ok": True})
                if self.path == "/_internal/native-stats":
                    nativePayload = json.loads(body)
                    if nativePayload.get("withPrometheus") is True:
                        return self.send_capture({
                            "path": self.path,
                            "peer": self.headers.get("X-NativeTv-Original-Remote", ""),
                            "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                            "body": body,
                        }, {
                            "stats": {
                                "ok": True,
                                "device": {"model": "Test TV"},
                                "system": {"firmware": "1.0", "webos": "9.0"},
                            },
                            "syslog": None,
                            "ntp": None,
                            "watch": None,
                        })
                if self.path == "/_internal/native-history":
                    observed.append({
                        "path": self.path,
                        "peer": self.headers.get("X-NativeTv-Original-Remote", ""),
                        "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                        "body": body,
                    })
                    payload = json.dumps(historyOverlay).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                    return
                self.send_capture({
                    "path": self.path,
                    "peer": self.headers.get("X-NativeTv-Original-Remote", ""),
                    "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                    "body": body,
                })

            def log_message(self, *_args):
                pass

        class HandoffCaptureHandler(BaseHTTPRequestHandler):
            def capture(self):
                length = int(self.headers.get("Content-Length", "0"))
                handoffObserved.append({
                    "path": self.path,
                    "peer": self.headers.get("X-NativeTv-Original-Remote", ""),
                    "secret": self.headers.get("X-NativeTv-Proxy-Secret", ""),
                    "body": self.rfile.read(length).decode("utf-8"),
                })
                payload = json.dumps(handoffObserved[-1]).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

            def do_GET(self):
                self.capture()

            def do_POST(self):
                self.capture()

            def log_message(self, *_args):
                pass

        port = unused_port_pair()
        upstreamPort = unused_port_pair((port, port + 1))
        upstream = HTTPServer(("127.0.0.1", upstreamPort), CaptureHandler)
        handoffUpstream = HTTPServer(("127.0.0.1", upstreamPort + 1),
                                     HandoffCaptureHandler)
        upstreamThread = threading.Thread(target=upstream.serve_forever, daemon=True)
        handoffThread = threading.Thread(target=handoffUpstream.serve_forever, daemon=True)
        upstreamThread.start()
        handoffThread.start()
        with tempfile.TemporaryDirectory(prefix="nativetv-front-door-") as folder:
            root = Path(folder)
            historyDirectory = root / "history"
            historyDirectory.mkdir()
            historyMonth = nowHour[:7]
            (historyDirectory / (historyMonth + ".json")).write_text(json.dumps({
                "v": 1,
                "hours": {nowHour: {"netflix": 300, "screen_off": 30}},
                "titles": {"netflix": "Netflix old"}
            }))
            assetsRoot = root / "assets"
            shutil.copytree(str(sourceAssets), str(assetsRoot))
            shutil.copytree(str(sourceAssets.parent / "assets" / "pwa"), str(assetsRoot / "pwa"))
            outside = root / "outside.js"
            outside.write_text("must not be served through an assets symlink")
            (assetsRoot / "ui" / "escape.js").symlink_to(outside)
            procRoot = root / "proc"
            processRoot = procRoot / "4242"
            processRoot.mkdir(parents=True)
            (procRoot / "uptime").write_text("100.0 200.0\n")
            systemLogs = root / "var" / "log"
            systemLogs.mkdir(parents=True)
            (systemLogs / "messages").write_text(
                "2026-10-07T12:00:00.000Z [4.0] user.info system [] system ready\n")
            nativeTvLog = root / "var" / "lib" / "cleantv" / "cleantv.log"
            nativeTvLog.parent.mkdir(parents=True)
            nativeTvLog.write_text(
                "2026-10-07T12:00:01.000Z [5.0] [INFO] app: serialNumber: \"000EXMP0S001\" at 192.168.1.12\n")
            (processRoot / "statm").write_text("1000 512 0 0")
            (processRoot / "cmdline").write_bytes(b"/usr/bin/fixture-proc\0--test")
            hdmiFixtureRoot = (Path(__file__).resolve().parent /
                               "fixtures" / "tv" / "hdmi20-c4")
            for number in range(4):
                receiver = procRoot / "lg" / "hdmi20" / ("port%d" % number)
                receiver.mkdir(parents=True)
                shutil.copyfile(str(hdmiFixtureRoot / ("port%d.status" % number)),
                                str(receiver / "status"))

            def writeCpuSnapshot(user, system, aggregate):
                fields = ["S"] + ["0"] * 19
                fields[11] = str(user)
                fields[12] = str(system)
                fields[19] = "7"
                (processRoot / "stat").write_text(
                    "4242 (fixture-proc) " + " ".join(fields))
                (procRoot / "stat").write_text(aggregate)

            writeCpuSnapshot(100, 50, "cpu 100 100 200 600 0 0 0 0 0 0\n")
            lunaCalls = root / "luna-calls"
            fakeLuna = root / "fake-luna-send"
            fakeLuna.write_text(
                "#!/usr/bin/env python3\n"
                "import json, os, sys\n"
                "args = sys.argv[1:]\n"
                "uri = args[args.index('-f') + 1].replace('luna://', '')\n"
                "with open(os.environ['TVWEB_LUNA_CAPTURE'], 'a') as output:\n"
                "    output.write(uri + '\\n')\n"
                "if uri == 'com.webos.service.config/getConfigs':\n"
                "    reply = {'returnValue': True, 'configs': {"
                "'inputMap.videoInputMapIndexInfo0': [{'assignment': {"
                "'hdmi1': '3', 'hdmi2': '2', 'hdmi3': '1', 'hdmi4': '0'}}]}}\n"
                "elif uri == 'com.webos.service.eim/getAllInputStatus':\n"
                "    reply = {'returnValue': True, 'devices': ["
                "{'id': 'HDMI_1', 'port': 1, 'label': 'Streamer', 'activate': True, 'hdmiPlugIn': True},"
                "{'id': 'HDMI_2', 'port': 2, 'label': 'HDMI 2', 'activate': False},"
                "{'id': 'HDMI_3', 'port': 3, 'label': 'HDMI 3', 'activate': False},"
                "{'id': 'HDMI_4', 'port': 4, 'label': 'PC', 'activate': True, 'hdmiPlugIn': True}] }\n"
                "elif uri == 'com.webos.applicationManager/getForegroundAppInfo':\n"
                "    reply = {'returnValue': True, 'appId': 'com.webos.app.hdmi1'}\n"
                "else:\n"
                "    reply = {'returnValue': False, 'errorText': 'Unknown method'}\n"
                "print(json.dumps(reply))\n")
            fakeLuna.chmod(0o700)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            (root / ".setup-pending").touch()
            (root / ".from-homebrew-channel").write_text("/test/homebrew-channel")
            config.write_text(json.dumps({"host": "127.0.0.1", "port": port,
                                          "token": "front-door-token",
                                          "allowControl": False, "allowPower": True,
                                          "prometheus": {"enabled": True}}))
            environment = os.environ.copy()
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_LUNA_CAPTURE"] = str(lunaCalls)
            environment["TVWEB_LOG"] = str(nativeTvLog)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "2", "--listen", "--node-port", str(upstreamPort),
                 "--assets-root", str(assetsRoot), "--proc-root", str(procRoot),
                 "--system-root", str(root), "--cpu-window-ms", "500"],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

            try:
                deadline = time.monotonic() + 5
                loopbackResponse = None
                last_error = None
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        response = urlopen("http://127.0.0.1:%d/api/caps" % port, timeout=1)
                        loopbackResponse = (response.status, response.read(), response.headers)
                        break
                    except (OSError, URLError) as error:
                        last_error = error
                        time.sleep(0.02)
                if loopbackResponse is None:
                    output = "daemon still running"
                    if process.poll() is not None:
                        output, _ = process.communicate(timeout=2)
                    self.fail("front door did not become ready: %r\n%s" % (last_error, output))
                self.assertEqual(loopbackResponse[0], 200,
                                 "a TV-local request should retain the legacy token bypass")
                self.assertEqual(loopbackResponse[2].get("Content-Type"), "application/json")
                self.assertEqual(loopbackResponse[2].get("Cache-Control"), "no-store")
                self.assertEqual(loopbackResponse[2].get("Referrer-Policy"), "no-referrer")
                caps = json.loads(loopbackResponse[1].decode("utf-8"))
                self.assertEqual(caps["allowControl"], False)
                self.assertEqual(caps["allowPower"], True)
                self.assertIsNone(caps["origin"], "loopback-only config must not publish a LAN origin")
                self.assertEqual(caps["version"], BUILT_VERSION)
                self.assertTrue(caps["fromHomebrewChannel"])
                self.assertTrue(caps["setupNeeded"])
                self.assertEqual(caps["key"], "front-door-token",
                                 "the native caps route reveals the token to the TV peer")
                self.assertEqual(len(observed), 0, "native capabilities must not reach Node")

                response = urlopen("http://127.0.0.1:%d/api/processes?all=%%31" % port,
                                    timeout=3)
                processes = json.loads(response.read().decode("utf-8"))
                self.assertEqual(response.status, 200)
                self.assertTrue(processes["ok"], "native process metrics should be available")
                self.assertEqual(processes["count"], 1)
                self.assertEqual(len(processes["top"]), 1,
                                 "all=1 should return every readable process")
                self.assertEqual(processes["top"][0]["pid"], 4242)
                self.assertEqual(processes["top"][0]["name"], "fixture-proc")
                self.assertEqual(len(observed), 0, "native process metrics must not reach Node")

                logsUrl = ("http://127.0.0.1:%d/api/logs?"
                           "sources=system%%2Cnativetv&limit=5&redact=1") % port
                response = urlopen(logsUrl, timeout=3)
                logs = json.loads(response.read().decode("utf-8"))
                self.assertEqual(response.status, 200)
                self.assertEqual(logs["ok"], True)
                self.assertEqual(logs["total"], 2)
                self.assertFalse(logs["incremental"])
                self.assertTrue(logs["sources"]["system"]["available"])
                self.assertTrue(logs["sources"]["nativetv"]["available"])
                self.assertIn("<SERIAL>", logs["entries"][1]["msg"])
                self.assertIn("<IP>", logs["entries"][1]["msg"])
                self.assertEqual(len(observed), 0, "native log reads must not reach Node")

                head = Request(logsUrl, method="HEAD")
                response = urlopen(head, timeout=3)
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), b"")
                self.assertEqual(response.headers.get("Content-Type"), "application/json")
                self.assertEqual(len(observed), 0, "native log HEAD must not reach Node")

                response = urlopen("http://127.0.0.1:%d/api/hdmi" % port, timeout=8)
                hdmi = json.loads(response.read().decode("utf-8"))
                self.assertTrue(hdmi["ok"])
                self.assertEqual(hdmi["inputs"][0]["signal"]["port"], 3)
                self.assertEqual(hdmi["inputs"][0]["signal"]["resolution"], "1920x1080")
                self.assertTrue(hdmi["inputs"][0]["active"])
                self.assertIsNone(hdmi["inputs"][1]["signal"])
                self.assertEqual(hdmi["inputs"][3]["signal"]["port"], 0)
                self.assertEqual(hdmi["inputs"][3]["signal"]["refreshHz"], 120)
                self.assertEqual(len(hdmi["ports"]), 4)
                self.assertEqual(len(observed), 0, "native HDMI telemetry must not reach Node")
                urlopen("http://127.0.0.1:%d/api/hdmi" % port, timeout=8).read()
                calls = lunaCalls.read_text().splitlines()
                self.assertEqual(calls.count("com.webos.service.config/getConfigs"), 1,
                                 "the fixed input map is fetched once")

                nodeCallsBeforeCpu = len(observed)

                def advanceCpuFixture():
                    time.sleep(0.15)
                    writeCpuSnapshot(350, 50, "cpu 200 100 300 1400 0 0 0 0 0 0\n")

                cpuFixture = threading.Thread(target=advanceCpuFixture, daemon=True)
                cpuFixture.start()
                response = urlopen("http://127.0.0.1:%d/api/cpu" % port, timeout=3)
                cpuFixture.join(timeout=1)
                cpu = json.loads(response.read().decode("utf-8"))
                self.assertEqual(response.status, 200)
                self.assertEqual(cpu["ok"], True)
                self.assertEqual(cpu["windowMs"], 500)
                self.assertEqual(cpu["active"], 1)
                self.assertEqual(cpu["busy"], 25)
                self.assertEqual(cpu["top"], [{"pid": 4242, "name": "fixture-proc", "pct": 25}])
                self.assertEqual(len(observed), nodeCallsBeforeCpu,
                                 "native CPU metrics must not reach Node")

                (procRoot / "stat").unlink()
                response = urlopen("http://127.0.0.1:%d/api/cpu" % port, timeout=3)
                self.assertEqual(json.loads(response.read().decode("utf-8")),
                                 {"ok": False, "error": "could not read /proc"})
                self.assertEqual(len(observed), nodeCallsBeforeCpu,
                                 "native CPU errors must not reach Node")

                response = urlopen("http://127.0.0.1:%d/api/proxy-test?k=front-door-token" % port,
                                   timeout=3)
                forwarded = json.loads(response.read().decode("utf-8"))
                status = response.status
                self.assertEqual(status, 200)
                self.assertEqual(forwarded["secret"], secret)
                self.assertIn(forwarded["peer"], ("127.0.0.1", "::1", "::ffff:127.0.0.1"))
                self.assertEqual(forwarded["path"], "/api/proxy-test?k=front-door-token")

                def assertRejectedPost(path, contentType, origin, expectedStatus):
                    request = Request("http://127.0.0.1:%d%s" % (port, path), data=b"{}",
                                      headers={"Content-Type": contentType, "Origin": origin},
                                      method="POST")
                    try:
                        urlopen(request, timeout=3)
                        self.fail("guarded POST should be rejected with %d" % expectedStatus)
                    except HTTPError as error:
                        self.assertEqual(error.code, expectedStatus)
                        refusal = json.loads(error.read().decode("utf-8"))
                        self.assertFalse(refusal["ok"])

                assertRejectedPost("/api/control", "text/plain", "http://evil.example", 415)
                assertRejectedPost("/api/control", "application/json; charset=utf-8",
                                   "http://evil.example", 403)
                assertRejectedPost("/api/apps/install/upload",
                                   "application/octet-stream; charset=binary",
                                   "http://127.0.0.1:%d" % port, 415)
                assertRejectedPost("/api/home/wallpapers/upload", "image/jpeg; charset=utf-8",
                                   "http://127.0.0.1:%d" % port, 415)
                self.assertEqual(len(observed), 1, "rejected CSRF requests must not reach Node")

                validPost = Request("http://127.0.0.1:%d/api/control" % port,
                                    data=b"{}",
                                    headers={"Content-Type": "application/json; charset=utf-8",
                                             "Origin": "http://127.0.0.1:%d" % port},
                                    method="POST")
                response = urlopen(validPost, timeout=3)
                answered = json.loads(response.read().decode("utf-8"))
                self.assertFalse(answered["ok"])
                self.assertIn(answered["error"], ("unknown action", "controls disabled in config"))
                self.assertEqual(len(observed), 1,
                                 "a control request is answered by the daemon, not Node")

                # The first load builds and compresses the page: 0.1 s here, 3 s under ASan
                # with libc++, about 40 s with libstdc++'s slower std::regex.
                response = urlopen("http://127.0.0.1:%d/" % port, timeout=120)
                dashboard = response.read().decode("utf-8")
                self.assertEqual(response.status, 200)
                self.assertEqual(response.headers.get("Cache-Control"), "no-store")
                self.assertNotIn('<link rel="stylesheet" href="/assets/ui/', dashboard)
                self.assertNotIn('<script src="/assets/ui/', dashboard)
                self.assertIn("<style>", dashboard)
                self.assertIn("<script>\n", dashboard)
                self.assertNotIn("ui.css", dashboard)

                compressedRequest = Request("http://127.0.0.1:%d/" % port,
                                            headers={"Accept-Encoding": "gzip;q=0.5"})
                response = urlopen(compressedRequest, timeout=3)
                self.assertEqual(response.headers.get("Content-Encoding"), "gzip")
                self.assertEqual(response.headers.get("Vary"), "Accept-Encoding")
                self.assertIn("<style>", gzip.decompress(response.read()).decode("utf-8"))
                uncompressedRequest = Request("http://127.0.0.1:%d/" % port,
                                              headers={"Accept-Encoding": "gzip;q=0"})
                response = urlopen(uncompressedRequest, timeout=3)
                self.assertIsNone(response.headers.get("Content-Encoding"))
                self.assertIn("<style>", response.read().decode("utf-8"))

                response = urlopen("http://127.0.0.1:%d/assets/ui/core.js" % port, timeout=3)
                coreScript = response.read().decode("utf-8")
                self.assertEqual(response.status, 200)
                self.assertEqual(response.headers.get("Content-Type"), "application/javascript")
                etag = response.headers.get("ETag")
                self.assertTrue(etag)
                self.assertIn("function", coreScript)
                conditional = Request("http://127.0.0.1:%d/assets/ui/core.js" % port,
                                      headers={"If-None-Match": etag})
                try:
                    urlopen(conditional, timeout=3)
                    self.fail("matching static-asset ETag should return 304")
                except HTTPError as error:
                    self.assertEqual(error.code, 304)

                response = urlopen("http://127.0.0.1:%d/assets/ui/core.js?v=1" % port,
                                   timeout=3)
                response.read()
                self.assertEqual(response.headers.get("Cache-Control"),
                                 "public, max-age=31536000, immutable")

                head = Request("http://127.0.0.1:%d/assets/ui/core.js" % port,
                               method="HEAD")
                response = urlopen(head, timeout=3)
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), b"")
                self.assertGreater(int(response.headers.get("Content-Length", "0")), 0)

                # The installable app: the manifest is not kept for a day, and the service worker,
                # which sits under /assets/pwa/, may control the dashboard at /.
                response = urlopen("http://127.0.0.1:%d/assets/pwa/manifest.webmanifest" % port, timeout=3)
                manifest = json.loads(response.read().decode("utf-8"))
                self.assertEqual(response.headers.get("Content-Type"),
                                 "application/manifest+json; charset=utf-8")
                self.assertEqual(response.headers.get("Cache-Control"), "no-cache")
                self.assertEqual(manifest["start_url"], "/")
                for icon in manifest["icons"]:
                    response = urlopen("http://127.0.0.1:%d%s" % (port, icon["src"]), timeout=3)
                    self.assertEqual(response.headers.get("Content-Type"), "image/png")
                    self.assertTrue(response.read().startswith(b"\x89PNG"), icon["src"])
                response = urlopen("http://127.0.0.1:%d/assets/pwa/sw.js" % port, timeout=3)
                self.assertEqual(response.headers.get("Service-Worker-Allowed"), "/")
                self.assertEqual(response.headers.get("Content-Type"), "application/javascript")
                self.assertIn("addEventListener('fetch'", response.read().decode("utf-8"))
                response = urlopen("http://127.0.0.1:%d/assets/ui/core.js" % port, timeout=3)
                response.read()
                self.assertIsNone(response.headers.get("Service-Worker-Allowed"),
                                  "only the service worker may widen its scope")

                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
                connection.request("GET", "/assets/setup.html?demo=1")
                response = connection.getresponse()
                self.assertEqual(response.status, 302)
                self.assertEqual(response.getheader("Location"),
                                 "/assets/google-tv/pages/setup/index.html?demo=1")
                response.read()
                connection.close()

                unsafe = "http://127.0.0.1:%d/assets/ui/%%2e%%2e/ui.html" % port
                try:
                    urlopen(unsafe, timeout=3)
                    self.fail("encoded traversal path should be rejected")
                except HTTPError as error:
                    self.assertEqual(error.code, 400)
                self.assertEqual(len(observed), 1, "native static routes must not reach Node")

                response = urlopen("http://127.0.0.1:%d/assets/ui/escape.js" % port, timeout=3)
                forwarded = json.loads(response.read().decode("utf-8"))
                self.assertEqual(forwarded["path"], "/assets/ui/escape.js")
                self.assertEqual(len(observed), 2,
                                 "an asset symlink escaping the root must not be read natively")

                request = Request("http://127.0.0.1:%d/api/hdmi" % port, data=b"{}",
                                  method="POST")
                try:
                    urlopen(request, timeout=3)
                    self.fail("a wrong method on a read-only route should be refused")
                except HTTPError as error:
                    self.assertEqual(error.code, 405)
                self.assertEqual(observed[-1]["path"], "/assets/ui/escape.js",
                                 "wrong methods on native routes do not reach Node")
                self.assertEqual(len(observed), 2)

                request = Request("http://127.0.0.1:%d/api/logs" % port, data=b"{}",
                                  method="POST")
                try:
                    urlopen(request, timeout=3)
                    self.fail("a wrong method on the logs route should be refused")
                except HTTPError as error:
                    self.assertEqual(error.code, 405)
                self.assertEqual(len(observed), 2)

                response = urlopen("http://127.0.0.1:%d/api/stats?with=settings" % port,
                                   timeout=5)
                nativeStats = json.loads(response.read().decode("utf-8"))
                self.assertEqual(response.status, 200)
                self.assertEqual(nativeStats["path"], "/_internal/native-stats")
                self.assertEqual(nativeStats["peer"], "",
                                 "the internal enrichment request must not forward a public peer")
                self.assertEqual(nativeStats["secret"], secret)
                nativePayload = json.loads(nativeStats["body"])
                self.assertTrue(nativePayload["system"]["ok"])
                self.assertTrue(nativePayload["withSettings"])
                self.assertEqual(set(nativePayload["system"]["cpu"]["statsWindow"].keys()),
                                 {"cores", "overall"})
                if nativePayload["system"]["net"] is not None:
                    self.assertIn("rate", nativePayload["system"]["net"])
                self.assertEqual(len(observed), 3)

                request = Request("http://127.0.0.1:%d/api/stats" % port, method="HEAD")
                with urlopen(request, timeout=5) as response:
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"")
                self.assertEqual(observed[-1]["path"], "/_internal/native-stats",
                                 "HEAD stats should use native collection and suppress the body")
                self.assertEqual(len(observed), 4)

                response = urlopen("http://127.0.0.1:%d/api/stats?fast=1" % port,
                                   timeout=3)
                fastStats = json.loads(response.read().decode("utf-8"))
                self.assertEqual(fastStats["path"], "/api/stats?fast=1",
                                 "the initial loading response keeps the Node compatibility path")
                self.assertEqual(len(observed), 5)

                response = urlopen("http://127.0.0.1:%d/api/stats?reader=publish" % port,
                                   timeout=5)
                publishStats = json.loads(response.read().decode("utf-8"))
                self.assertEqual(response.status, 200)
                self.assertEqual(publishStats["path"], "/_internal/native-stats")
                publishPayload = json.loads(publishStats["body"])
                self.assertTrue(publishPayload["system"]["ok"])
                self.assertEqual(set(publishPayload["system"]["cpu"]["statsWindow"].keys()),
                                 {"cores", "overall"})
                if publishPayload["system"]["net"] is not None:
                    self.assertIn("rate", publishPayload["system"]["net"])
                self.assertEqual(len(observed), 6,
                                 "unexpected requests during publish sample: %r" %
                                 [item["path"] for item in observed])

                historyUrl = "http://127.0.0.1:%d/api/history?days=35" % port
                response = urlopen(historyUrl, timeout=5)
                history = json.loads(response.read().decode("utf-8"))
                self.assertEqual(history["ok"], True)
                self.assertEqual(history["enabled"], True)
                self.assertEqual(history["current"], "hdmi2")
                self.assertEqual(history["hours"][nowHour],
                                 {"netflix": 450, "screen_off": 30, "hdmi2": 120})
                self.assertEqual(history["titles"]["netflix"], "Netflix")
                self.assertEqual(history["titles"]["hdmi2"], "PlayStation")
                self.assertEqual(observed[-1]["path"], "/_internal/native-history")
                self.assertEqual(observed[-1]["peer"], "",
                                 "the history overlay request must not forward a public peer")
                self.assertEqual(observed[-1]["secret"], secret)
                self.assertEqual(sum(1 for item in observed
                                     if item["path"] == "/_internal/native-history"), 1)

                request = Request(historyUrl, method="HEAD")
                with urlopen(request, timeout=5) as response:
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"")
                self.assertEqual(observed[-1]["path"], "/_internal/native-history")
                self.assertEqual(sum(1 for item in observed
                                     if item["path"] == "/_internal/native-history"), 2)

                request = Request(historyUrl, data=b"{}", method="POST")
                with urlopen(request, timeout=3) as response:
                    fallback = json.loads(response.read().decode("utf-8"))
                self.assertEqual(fallback["path"], "/api/history?days=35",
                                 "other history methods retain the Node fallback")
                self.assertEqual(observed[-1]["path"], "/api/history?days=35")
                self.assertEqual(sum(1 for item in observed
                                     if item["path"] == "/api/history?days=35"), 1)

                prometheusUrl = "http://127.0.0.1:%d/api/prometheus/metrics" % port
                response = urlopen(prometheusUrl, timeout=5)
                prometheus = response.read().decode("utf-8")
                self.assertEqual(response.status, 200)
                self.assertEqual(response.headers.get("Content-Type"),
                                 "text/plain; version=0.0.4; charset=utf-8")
                self.assertIn("# HELP nativetv_info", prometheus)
                self.assertIn('nativetv_info{model="Test TV"', prometheus)
                self.assertIn('version="%s"' % BUILT_VERSION, prometheus)
                self.assertEqual(observed[-1]["path"], "/_internal/native-stats")
                self.assertEqual(observed[-1]["peer"], "")
                self.assertEqual(observed[-1]["secret"], secret)
                prometheusPayload = json.loads(observed[-1]["body"])
                self.assertTrue(prometheusPayload["withPrometheus"])
                self.assertTrue(prometheusPayload["system"]["ok"])
                self.assertEqual(set(prometheusPayload["system"]["cpu"]["statsWindow"].keys()),
                                 {"cores", "overall"})

                request = Request(prometheusUrl, method="HEAD")
                with urlopen(request, timeout=5) as response:
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"")
                self.assertEqual(observed[-1]["path"], "/_internal/native-stats",
                                 "HEAD Prometheus should use native collection and suppress its body")

                request = Request(prometheusUrl, data=b"{}", method="POST")
                with urlopen(request, timeout=3) as response:
                    fallback = json.loads(response.read().decode("utf-8"))
                self.assertEqual(fallback["path"], "/api/prometheus/metrics",
                                 "other Prometheus methods retain the Node fallback")
                self.assertEqual(observed[-1]["path"], "/api/prometheus/metrics")

                process.send_signal(signal.SIGTERM)
                output, _ = process.communicate(timeout=5)
                self.assertEqual(process.returncode, 0, output)
                self.assertIn("HTTP front door=active", output)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=3)
                if process.stdout:
                    process.stdout.close()
                upstream.shutdown()
                upstream.server_close()
                handoffUpstream.shutdown()
                handoffUpstream.server_close()
                upstreamThread.join(timeout=3)
                handoffThread.join(timeout=3)
    def test_native_last_app_internal_bridge(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        secret = "last-app-proxy-secret-0123456789abcdef"
        token = "last-app-route-token"

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                self.rfile.read(length)
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-last-app-") as folder:
            root = Path(folder)
            dataRoot = root / "data"
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            staging = root / "install-stage"
            assets.mkdir()
            staging.mkdir()
            packageFile = staging / "com.example.app.ipk"
            packageBytes = app_install_ipk()
            packageFile.write_bytes(packageBytes)
            packageSha256 = hashlib.sha256(packageBytes).hexdigest()
            installLog = root / "install-arguments.jsonl"
            installMode = root / "install-mode"
            installMode.write_text("installed")
            installLuna = root / "install-luna-send"
            installLuna.write_text(
                "#!/usr/bin/env python3\n"
                "import json, os, sys, time\n"
                "args = sys.argv[1:]\n"
                "uri = next((arg for arg in args if arg.startswith('luna://')), '')\n"
                "if not uri.endswith('/dev/install'):\n"
                "    fake = os.environ['NATIVETV_TEST_FAKE_LUNA']\n"
                "    os.execv(fake, [fake] + args)\n"
                "with open(os.environ['NATIVETV_TEST_INSTALL_LOG'], 'a') as output:\n"
                "    output.write(json.dumps(args) + '\\n')\n"
                "mode = open(os.environ['NATIVETV_TEST_INSTALL_MODE']).read().strip()\n"
                "if mode == 'failed':\n"
                "    print(json.dumps({'returnValue': False, 'errorText': 'denied'}), flush=True)\n"
                "elif mode == 'error-code':\n"
                "    print(json.dumps({'statusValue': 99, 'details': {'errorCode': -5, 'reason': 'package is corrupt'}}), flush=True)\n"
                "elif mode.startswith('closed') or mode.startswith('timeout'):\n"
                "    print(json.dumps({'returnValue': True, 'statusValue': 5}), flush=True)\n"
                "    if mode.startswith('closed'): raise SystemExit(0)\n"
                "    time.sleep(20)\n"
                "else:\n"
                "    print(json.dumps({'returnValue': True, 'statusValue': 10}), flush=True)\n"
                "    print(json.dumps({'statusValue': 30, 'details': {'packageId': 'com.example.app'}}), flush=True)\n"
                "    time.sleep(20)\n")
            installLuna.chmod(0o700)
            elevateDirectory = (systemRoot / "media/developer/apps/usr/palm/services/"
                                "org.webosbrew.hbchannel.service")
            elevateDirectory.mkdir(parents=True)
            elevateLog = elevateDirectory / "calls.log"
            elevateExecutable = elevateDirectory / "elevate-service"
            elevateExecutable.write_text(
                "#!/bin/sh\n"
                "printf '%s\\n' \"$1\" >> " + shlex.quote(str(elevateLog)) + "\n"
                "if [ \"$1\" = 'com.example.app.two' ]; then\n"
                "  echo denied >&2\n"
                "  exit 7\n"
                "fi\n"
                "exit 0\n")
            elevateExecutable.chmod(0o700)
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(installLuna)
            environment["TVWEB_DATA_DIR"] = str(dataRoot)
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["TVWEB_INSTALL_STAGING"] = str(staging)
            environment["NATIVETV_TEST_FAKE_LUNA"] = str(fakeLuna)
            environment["NATIVETV_TEST_INSTALL_LOG"] = str(installLog)
            environment["NATIVETV_TEST_INSTALL_MODE"] = str(installMode)
            environment["NATIVETV_FAKE_LUNA_MODE"] = "app-install-recovery"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def post(payload, proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/last-app" % publicPort,
                    data=json.dumps(payload).encode("utf-8"), method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=5) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def postAppsState(payload, proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/apps-state" % publicPort,
                    data=json.dumps(payload).encode("utf-8"), method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=5) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def postElevation(payload, proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/apps/elevated" % publicPort,
                    data=json.dumps(payload).encode("utf-8"), method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=5) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def postInstallerJob(payload, proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/apps/install-job" % publicPort,
                    data=json.dumps(payload).encode("utf-8"), method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=5) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def postAppElevationRun(payload, proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/apps/elevate" % publicPort,
                    data=json.dumps(payload).encode("utf-8"), method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=5) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def postAppInstallRun(payload, proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/apps/install/run" % publicPort,
                    data=json.dumps(payload).encode("utf-8"), method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def postInstalledApps(proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/apps/install/apps" % publicPort,
                    data=b"{}", method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def postAppInspect(payload, proxySecret=None, originalRemote=None):
                headers = {"Content-Type": "application/json"}
                if proxySecret is not None:
                    headers["X-NativeTv-Proxy-Secret"] = proxySecret
                if originalRemote is not None:
                    headers["X-NativeTv-Original-Remote"] = originalRemote
                req = Request(
                    "http://127.0.0.1:%d/_internal/apps/inspect" % publicPort,
                    data=json.dumps(payload).encode("utf-8"), method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    req = Request("http://127.0.0.1:%d/api/caps" % publicPort,
                                  headers={"Authorization": "Bearer " + token})
                    try:
                        with urlopen(req, timeout=2):
                            ready = True
                            break
                    except (OSError, URLError):
                        time.sleep(0.03)
                if not ready:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=6)
                    self.fail("native daemon did not start:\n" + output[-4000:])

                path = dataRoot / "last_app.json"
                status, body = post({"app": "Netflix", "app_id": "netflix"})
                self.assertEqual(status, 403, body.decode("utf-8", "replace"))
                status, body = post({"app": "Netflix", "app_id": "netflix"}, "wrong-secret")
                self.assertEqual(status, 403, body.decode("utf-8", "replace"))
                status, body = post(
                    {"app": "Netflix", "app_id": "netflix"}, secret, "192.0.2.20")
                self.assertEqual(status, 403, body.decode("utf-8", "replace"))
                self.assertFalse(path.exists(), "refused requests must not persist a last app")

                status, body = post(
                    {"app": "Netflix", "app_id": "netflix", "ignored": "drop"}, secret)
                self.assertEqual(status, 204, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(path.read_text()), {
                    "app": "Netflix", "app_id": "netflix"
                })
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)

                status, body = post({"app": "YouTube"}, secret)
                self.assertEqual(status, 400, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(path.read_text()), {
                    "app": "Netflix", "app_id": "netflix"
                }, "invalid snapshots must preserve the last good file")

                status, body = post({"app": None, "app_id": "youtube"}, secret)
                self.assertEqual(status, 204, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(path.read_text()), {
                    "app": None, "app_id": "youtube"
                })

                process.send_signal(signal.SIGTERM)
                output, _ = process.communicate(timeout=6)
                self.assertEqual(process.returncode, 0, output)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=3)
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)
    def test_native_devtools_firewall_internal_bridge(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        secret = "devtools-proxy-secret-0123456789abcdef"
        token = "devtools-route-token"

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                self.rfile.read(length)
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-devtools-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            procRoot = root / "proc"
            binaryDirectory = systemRoot / "usr/sbin"
            devmode = systemRoot / "var/luna/preferences/devmode_enabled"
            ruleState = root / "iptables-rule"
            ruleCalls = root / "iptables-calls"
            assets.mkdir()
            binaryDirectory.mkdir(parents=True)
            devmode.parent.mkdir(parents=True)
            devmode.write_text("1\n")
            (procRoot / "net").mkdir(parents=True)
            (procRoot / "net/ip_tables_names").write_text("filter\n")
            iptables = binaryDirectory / "iptables"
            iptables.write_text(
                "#!/bin/sh\n"
                "echo \"$1\" >> \"$NATIVETV_IPTABLES_CALLS\"\n"
                "case \"$1\" in\n"
                "  -C) test -f \"$NATIVETV_IPTABLES_RULE\" ;;\n"
                "  -I) touch \"$NATIVETV_IPTABLES_RULE\" ;;\n"
                "  -D) rm -f \"$NATIVETV_IPTABLES_RULE\" ;;\n"
                "  *) exit 2 ;;\n"
                "esac\n")
            iptables.chmod(0o755)
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True, "allowNetworkDebugger": True,
                "mqtt": {"password": "preserve-this-secret"},
                "custom": {"setting": "keep"}
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["NATIVETV_IPTABLES_RULE"] = str(ruleState)
            environment["NATIVETV_IPTABLES_CALLS"] = str(ruleCalls)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(procRoot),
                 "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)
            output = ""

            def request(allowed, withSecret=True):
                data = json.dumps({"allowNetworkDebugger": allowed}).encode("utf-8")
                headers = {"Content-Type": "application/json"}
                if withSecret:
                    headers["X-NativeTv-Proxy-Secret"] = secret
                req = Request("http://127.0.0.1:%d/_internal/devtools" % publicPort,
                              data=data, method="POST", headers=headers)
                try:
                    with urlopen(req, timeout=8) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    req = Request("http://127.0.0.1:%d/api/caps" % publicPort,
                                  headers={"Authorization": "Bearer " + token})
                    try:
                        with urlopen(req, timeout=2):
                            ready = True
                            break
                    except (OSError, URLError):
                        time.sleep(0.03)
                if not ready:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=6)
                    self.fail("native daemon did not start:\n" + output[-4000:])

                status, body = request(False, withSecret=False)
                self.assertEqual(status, 403, body.decode("utf-8", "replace"))
                self.assertFalse(ruleState.exists(), "missing secret must not change firewall state")

                configLock = Path(str(config) + ".lock")
                configLock.mkdir()
                (configLock / "owner").write_text("%d:active-writer" % os.getpid())
                status, body = request(False)
                self.assertEqual(status, 500, body.decode("utf-8", "replace"))
                refusal = json.loads(body)
                self.assertFalse(refusal["ok"])
                self.assertTrue(refusal["handled"])
                self.assertFalse(refusal["persisted"])
                self.assertIn("config file lock", refusal["error"])
                self.assertFalse(ruleState.exists(), "firewall changed before config was saved")
                self.assertFalse(ruleCalls.exists(), "failed config persistence must not run firewall commands")
                self.assertIs(json.loads(config.read_text())["allowNetworkDebugger"], True)
                shutil.rmtree(configLock)

                status, body = request(False)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": True, "devtools": "closed", "handled": True, "persisted": True
                })
                self.assertTrue(ruleState.exists())
                saved = json.loads(config.read_text())
                self.assertIs(saved["allowNetworkDebugger"], False)
                self.assertEqual(saved["host"], "127.0.0.1")
                self.assertEqual(saved["token"], token)
                self.assertEqual(saved["mqtt"]["password"], "preserve-this-secret")
                self.assertEqual(saved["custom"], {"setting": "keep"})
                self.assertEqual(config.stat().st_mode & 0o777, 0o600)
                status, body = request(False)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body)["devtools"], "closed")
                self.assertIs(json.loads(config.read_text())["allowNetworkDebugger"], False)
                self.assertEqual(ruleCalls.read_text().splitlines(), ["-C", "-I", "-C"],
                                 "repeated startup sync must not duplicate the rule")

                status, body = request(True)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": True, "devtools": "allowed", "handled": True, "persisted": True
                })
                self.assertIs(json.loads(config.read_text())["allowNetworkDebugger"], True)
                self.assertFalse(ruleState.exists())
                callsBeforeDevModeOff = ruleCalls.read_text().splitlines()
                devmode.unlink()
                status, body = request(False)
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {
                    "ok": True, "devtools": "off", "handled": True, "persisted": True
                })
                self.assertIs(json.loads(config.read_text())["allowNetworkDebugger"], False)
                self.assertEqual(ruleCalls.read_text().splitlines(), callsBeforeDevModeOff,
                                 "Developer Mode off must leave firewall rules untouched")

                process.send_signal(signal.SIGTERM)
                output, _ = process.communicate(timeout=6)
                self.assertEqual(process.returncode, 0, output)
                self.assertIn("command-policy: action=devtools-firewall result=success", output)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=3)
                node.shutdown()
                node.server_close()
                nodeThread.join(timeout=3)
    def _home_world(self, root, publicPort, token, secret, mode, probeExit=0, nativeClient=None):
        """The files and scripts of a TV that can take LG's Home's place (webOS 11.2, as the lifecycle test has it),
        and the daemon's environment against the stand-in luna-send."""
        from types import SimpleNamespace
        binary = Path(sys.argv[1]).resolve()
        world = SimpleNamespace(root=root, binary=binary, port=publicPort, token=token, secret=secret)
        world.data = root / "data"
        world.data.mkdir()
        world.assets = root / "assets"
        world.system = root / "system"
        world.proc = root / "proc"
        world.proc.mkdir()
        # The dashboard app's payload as a package stages it, which the daemon stages over LG's Home.
        stage_client_stand_in(world.assets / "dashboard-app")
        systemBin = world.system / "bin"
        systemBin.mkdir(parents=True)
        (systemBin / "sh").symlink_to("/bin/sh")
        world.earlyFlag = world.system / "var/lib/cleantv/early-home"
        world.earlyFlag.parent.mkdir(parents=True)
        earlyManifest = world.system / "var/luna-service2-dev/manifests.d/com.webos.nativetv.boot.json"
        earlyServiceDir = world.assets / "early-service"
        earlyServiceDir.mkdir(parents=True)
        (earlyServiceDir / "install.sh").write_text(
            "#!/bin/sh\n"
            "if [ \"$1\" = install ]; then\n"
            "  mkdir -p \"" + str(earlyManifest.parent) + "\"\n"
            "  : > \"" + str(earlyManifest) + "\"\n"
            "else\n"
            "  rm -f \"" + str(earlyManifest) + "\"\n"
            "fi\n")
        originalHome = root / "lg-home"
        originalHome.mkdir()
        (originalHome / "appinfo.json").write_text('{"id":"com.webos.app.home","type":"native"}\n')
        layoutDir = world.system / "mnt/lg/cmn_data/manifest"
        layoutDir.mkdir(parents=True)
        etc = world.system / "etc"
        etc.mkdir()
        (etc / "issue").write_text("webOS TV 11.2.0\n")
        samSchema = etc / "palm/schemas/sam/applicationManager.blockSystemApp.schema"
        samSchema.parent.mkdir(parents=True)
        samSchema.write_text('{"properties":{"forceBlockSystemApp":{"type":"boolean"}}}\n')
        original = '<home><!-- original LG layout --></home>\n'
        (layoutDir / "home_layoutShelfView.xml").write_text(original)
        (layoutDir / "home_layout.xml").write_text(original)
        fakeProcHome = world.proc / "2000000000"
        fakeProcHome.mkdir()
        (fakeProcHome / "cmdline").write_bytes(b"/usr/bin/com.webos.app.home\0")
        world.appDirectory = world.system / "usr/palm/applications/com.webos.app.home"
        world.appDirectory.parent.mkdir(parents=True)
        world.appDirectory.symlink_to(originalHome, target_is_directory=True)
        world.originalHome = originalHome
        world.mountLog = root / "mount.log"
        world.mounted = root / "home-mounted"
        world.samType = root / "sam-home-type"
        world.samType.write_text("native\n")
        mount = systemBin / "mount"
        mount.write_text(
            "#!/bin/sh\n"
            "printf '%s\\n' \"$*\" >> \"" + str(world.mountLog) + "\"\n"
            "[ \"$1\" = \"--bind\" ] || exit 2\n"
            "rm -f \"$3\" && ln -s \"$2\" \"$3\" && touch \"" + str(world.mounted) + "\"\n")
        mount.chmod(0o755)
        umount = systemBin / "umount"
        umount.write_text(
            "#!/bin/sh\n"
            "target=\"$1\"\n"
            "[ \"$1\" != \"-l\" ] || target=\"$2\"\n"
            "rm -f \"$target\" && ln -s \"" + str(originalHome) + "\" \"$target\" && rm -f \"" +
            str(world.mounted) + "\"\n")
        umount.chmod(0o755)
        world.client = probe_stand_in(root, probeExit)
        world.clientCalls = root / "probe-calls"
        world.clientExit = root / "probe-exit"
        world.unregistered = root / "unregistered"   # while it exists, sam does not know the client app
        world.foreground = root / "foreground.json"
        world.running = root / "running.json"
        world.running.write_text(json.dumps({"running": []}))
        world.details = root / "luna-details.jsonl"
        world.config = root / "config.json"
        client = {"path": str(world.client)}
        client.update(nativeClient or {})
        world.config.write_text(json.dumps({
            "host": "127.0.0.1", "port": publicPort, "token": token, "allowControl": True,
            "allowExperimentalHome": True, "nativeClient": client}))
        world.environment = os.environ.copy()
        world.environment.update({
            "TVWEB_LUNA_SEND": str(binary.parent / "native-fake-luna-send"),
            "NATIVETV_FAKE_LUNA_MODE": mode,
            "NATIVETV_FAKE_HOME_TAKEOVER_TYPE": str(world.samType),
            "NATIVETV_FAKE_HOME_TAKEOVER_MOUNTED": str(world.mounted),
            "NATIVETV_FAKE_HOME_TAKEOVER_APPINFO": str(world.appDirectory / "appinfo.json"),
            "NATIVETV_FAKE_HOME_TAKEOVER_REFUSE": str(root / "sam-refuse"),
            "NATIVETV_FAKE_LUNA_DETAILS": str(world.details),
            "NATIVETV_FAKE_LUNA_FOREGROUND_FILE": str(world.foreground),
            "NATIVETV_FAKE_LUNA_RUNNING_FILE": str(world.running),
            "NATIVETV_FAKE_LUNA_UNREGISTERED": str(root / "unregistered"),
            "TVWEB_DATA_DIR": str(world.data),
            "TVWEB_PROXY_SECRET": secret,
        })
        world.command = lambda *extra: [
            str(binary), "--config", str(world.config), "--assets-root", str(world.assets),
            "--proc-root", str(world.proc), "--system-root", str(world.system)] + list(extra)
        return world

    def _home_api(self, world, path, post=False):
        request = Request("http://127.0.0.1:%d%s" % (world.port, path),
                          data=b"{}" if post else None, method="POST" if post else "GET",
                          headers={"Authorization": "Bearer " + world.token,
                                   "Content-Type": "application/json"})
        try:
            with urlopen(request, timeout=15) as response:
                return response.status, json.loads(response.read())
        except HTTPError as error:
            return error.code, json.loads(error.read())

    def _forget_probe(self, world):
        for name in ("native-probe.json", "native-probe.json.last-good"):
            (world.data / name).unlink(missing_ok=True)

    def _wait_until(self, condition, seconds, message):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if condition():
                return
            time.sleep(0.05)
        self.fail(message)

    def _stop_daemon(self, process):
        if process.poll() is None:
            process.send_signal(signal.SIGTERM)
            try:
                return process.communicate(timeout=6)[0]
            except subprocess.TimeoutExpired:
                process.kill()
                return process.communicate(timeout=3)[0]
        return ""

    def _start_home_daemon(self, world, nodeFree=False, orchestrator=False):
        nodePort = unused_port_pair((world.port, world.port + 1))
        environment = dict(world.environment)
        if orchestrator:
            environment["TVWEB_NATIVE_STATE"] = "1"
            environment["TVWEB_NATIVE_HOME_ORCH"] = "1"
        process = subprocess.Popen(
            [str(world.binary), "--config", str(world.config), "--heartbeat", str(world.root / "cleantv.beat"),
             "--workers", "12", "--listen", "--node-port", str(nodePort), "--assets-root", str(world.assets),
             "--proc-root", str(world.proc), "--system-root", str(world.system)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

        def answers():
            try:
                req = Request("http://127.0.0.1:%d/api/caps" % world.port,
                              headers={"Authorization": "Bearer " + world.token})
                with urlopen(req, timeout=2):
                    return True
            except (OSError, URLError):
                return False
        self._wait_until(lambda: process.poll() is not None or answers(), 10, "the daemon did not answer")
        if process.poll() is not None:
            self.fail("daemon exited early:\n" + process.stdout.read())
        return process
    def test_native_node_free_start_serves_without_node(self):
        # TVWEB_NODE_FREE=1 (cleantvctl, from native.env): the daemon is the whole server.
        # Nothing listens on the Node port, no proxy secret is given, and a control,
        # stats, settings, a restart and the shutdown all work.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        fixture = json.loads((Path(__file__).parent / "fixtures/system-metrics.json").read_text())
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "node-free-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-nodefree-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            data = root / "data"
            (assets / "screensavers").mkdir(parents=True)
            (root / "proc/net").mkdir(parents=True)
            (root / "system/etc").mkdir(parents=True)
            data.mkdir()
            (data / ".setup-pending").touch()
            restarts = root / "restarts"
            (data / "cleantvctl").write_text('#!/bin/sh\necho "$@" >> "%s"\n' % restarts)
            (root / "native-system.json").write_text(json.dumps(fixture["expected"]))
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True}))
            environment = os.environ.copy()
            environment.pop("TVWEB_PROXY_SECRET", None)
            environment["TVWEB_NODE_FREE"] = "1"
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(data)
            environment["TVWEB_STATS_SYSTEM_JSON"] = str(root / "native-system.json")
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(root / "proc"),
                 "--system-root", str(root / "system")],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path, method="GET", payload=None):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path), method=method,
                              data=None if payload is None else json.dumps(payload).encode(),
                              headers={"Authorization": "Bearer " + token,
                                       "Content-Type": "application/json"})
                try:
                    with urlopen(req, timeout=20) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            output = ""
            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        if request("/api/caps")[0] == 200:
                            break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                status, body = request("/api/control", "POST", {"action": "mute", "mute": True})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))

                status, body = request("/api/stats")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertIn("capabilities", json.loads(body))

                status, body = request("/api/settings")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body)["status"]["state"], "disabled")

                status, body = request("/api/nothing-here")
                self.assertEqual(status, 404, "a path nothing serves is not found, not forwarded")

                # A setting that restarts the server: the readiness check and the restart
                # are the daemon's own, and reach cleantvctl.
                status, body = request("/api/control", "POST",
                                       {"action": "setDashboardPort",
                                        "value": unused_port_pair((publicPort, publicPort + 1,
                                                                   nodePort, nodePort + 1))})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline and not restarts.exists():
                    time.sleep(0.05)
                self.assertEqual(restarts.read_text().strip(), "restart")
                with self.assertRaises(OSError):
                    socket.create_connection(("127.0.0.1", nodePort), timeout=1).close()
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                try:
                    output = process.communicate(timeout=8)[0]
                except subprocess.TimeoutExpired:
                    process.kill()
                    output = process.communicate(timeout=3)[0]
            self.assertEqual(process.returncode, 0, "shutdown was not clean:\n" + output)
            self.assertNotIn("state bridge", output, "the daemon tried to tell a Node that is not there")
            self.assertNotIn("native service unavailable", output)
    def test_native_stats_reuse_and_invalidation(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        fixture = json.loads((Path(__file__).parent / "fixtures/system-metrics.json").read_text())
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "stats-invalidation-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-stats-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            (assets / "screensavers").mkdir(parents=True)
            (root / "proc/net").mkdir(parents=True)
            (root / "system/etc").mkdir(parents=True)
            (root / "native-system.json").write_text(json.dumps(fixture["expected"]))
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True}))
            details = root / "luna-details"
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "stats-secret-0123456789abcdef-0123"
            environment["TVWEB_NATIVE_STATS"] = "1"
            environment["TVWEB_STATS_SYSTEM_JSON"] = str(root / "native-system.json")
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(root / "proc"),
                 "--system-root", str(root / "system")],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path, method="GET", payload=None):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path), method=method,
                              data=None if payload is None else json.dumps(payload).encode(),
                              headers={"Authorization": "Bearer " + token,
                                       "Content-Type": "application/json"})
                try:
                    with urlopen(req, timeout=20) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def lunaCalls():
                return len(details.read_text().splitlines()) if details.exists() else 0

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        if request("/api/caps")[0] == 200:
                            break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                status, body = request("/api/stats?fast=1")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertIn("device", json.loads(body),
                              "the first load must show what is known, or the whole read")
                status, body = request("/api/stats")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertIn("capabilities", json.loads(body))
                afterFirst = lunaCalls()
                self.assertGreater(afterFirst, 0, "the first collection must ask the TV")
                status, _ = request("/api/stats")
                self.assertEqual(status, 200)
                self.assertEqual(lunaCalls(), afterFirst,
                                 "a read within 1.5 s must be answered from the last one")
                status, body = request("/api/control", "POST", {"action": "mute", "mute": True})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                afterWrite = lunaCalls()
                status, _ = request("/api/stats")
                self.assertEqual(status, 200)
                self.assertGreater(lunaCalls(), afterWrite,
                                   "an accepted control must make the next read fresh")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)

    def start_control_daemon(self, folder, extra=None, statsFixture=False):
        binary = Path(sys.argv[1]).resolve()
        root = Path(folder)
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        (root / "assets/screensavers").mkdir(parents=True)
        (root / "proc/net").mkdir(parents=True)
        (root / "system/etc").mkdir(parents=True)
        (root / "config.json").write_text(json.dumps({
            "host": "127.0.0.1", "port": publicPort, "token": "t", "allowControl": True}))
        environment = os.environ.copy()
        environment["TVWEB_LUNA_SEND"] = str(binary.parent / "native-fake-luna-send")
        environment["TVWEB_DATA_DIR"] = str(root / "data")
        environment["TVWEB_PROXY_SECRET"] = "control-secret-0123456789abcdef-0123"
        environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(root / "luna-details")
        if statsFixture:
            fixture = json.loads((Path(__file__).parent / "fixtures/system-metrics.json").read_text())
            (root / "native-system.json").write_text(json.dumps(fixture["expected"]))
            environment["TVWEB_NATIVE_STATS"] = "1"
            environment["TVWEB_STATS_SYSTEM_JSON"] = str(root / "native-system.json")
        environment.update(extra or {})
        process = subprocess.Popen(
            [str(binary), "--config", str(root / "config.json"),
             "--heartbeat", str(root / "cleantv.beat"), "--workers", "4", "--listen",
             "--node-port", str(nodePort), "--assets-root", str(root / "assets"),
             "--proc-root", str(root / "proc"), "--system-root", str(root / "system")],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

        def request(path, method="GET", payload=None):
            req = Request("http://127.0.0.1:%d%s" % (publicPort, path), method=method,
                          data=None if payload is None else json.dumps(payload).encode(),
                          headers={"Authorization": "Bearer t",
                                   "Content-Type": "application/json"})
            try:
                with urlopen(req, timeout=20) as response:
                    return response.status, response.read()
            except HTTPError as error:
                return error.code, error.read()

        deadline = time.monotonic() + 8
        while time.monotonic() < deadline and process.poll() is None:
            try:
                if request("/api/caps")[0] == 200:
                    break
            except (OSError, URLError):
                time.sleep(0.03)
        self.assertIsNone(process.poll(), "daemon exited early")
        return process, request, root / "luna-details"

    def stop_control_daemon(self, process):
        if process.poll() is None:
            process.send_signal(signal.SIGTERM)
            try:
                process.communicate(timeout=6)
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate(timeout=3)

    def test_native_sound_output_gives_up_after_four_seconds(self):
        # A B8 on HDMI ARC with nothing answering never reports the new route:
        # the change is still answered, once the audio service has been polled
        # for 4 s (test-sound-output.js).
        with tempfile.TemporaryDirectory(prefix="nativetv-native-sound-") as folder:
            process, request, details = self.start_control_daemon(
                folder, {"NATIVETV_FAKE_LUNA_SOUND_STUCK": "1"})
            try:
                started = time.monotonic()
                status, body = request("/api/control", "POST",
                                       {"action": "sound_output", "value": "external_arc"})
                took = time.monotonic() - started
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body), {"ok": True})
                self.assertGreaterEqual(took, 3.8, "answered before the 4 s were up")
                self.assertLess(took, 6.5, "answered long after the 4 s")
                polls = [json.loads(line) for line in details.read_text().splitlines()]
                self.assertGreaterEqual(len([call for call in polls if call["uri"] ==
                                             "com.webos.service.audio/master/getVolume"]), 4,
                                        "the route is read again while waiting")
            finally:
                self.stop_control_daemon(process)

    def test_native_refused_volume_is_noted_in_stats(self):
        # A volume change the TV refuses where the sound goes now is passed to the
        # stats collector, which stops offering the volume there (test-controls.js).
        with tempfile.TemporaryDirectory(prefix="nativetv-native-refused-") as folder:
            process, request, details = self.start_control_daemon(
                folder, {"NATIVETV_FAKE_LUNA_MODE": "quick-access"}, statsFixture=True)
            try:
                status, body = request("/api/stats")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertNotEqual(json.loads(body)["volume_control"], "none",
                                    "the volume can be set before the refusal")
                request("/api/control", "POST", {"action": "volume", "value": 0})
                status, body = request("/api/stats")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                self.assertEqual(json.loads(body)["volume_control"], "none",
                                 "a refusal for this output must stop offering volume")
            finally:
                self.stop_control_daemon(process)

    def test_native_mute_presses_the_remote_key_for_bluetooth(self):
        # setMuted leaves a Bluetooth speaker playing; the remote's mute key (113)
        # silences it, and since it toggles it is pressed only for a change.
        with tempfile.TemporaryDirectory(prefix="nativetv-native-bt-mute-") as folder:
            process, request, details = self.start_control_daemon(
                folder, {"NATIVETV_FAKE_LUNA_MODE": "bluetooth-mute"})
            try:
                def mute(value):
                    status, body = request("/api/control", "POST",
                                           {"action": "mute", "value": value})
                    self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                    self.assertEqual(json.loads(body), {"ok": True})
                    calls = [json.loads(line) for line in details.read_text().splitlines()]
                    self.assertFalse([call for call in calls
                                      if call["uri"] == "com.webos.audio/setMuted"],
                                     "setMuted is not used for a Bluetooth output")
                    return [call for call in calls if call["uri"] ==
                            "com.webos.service.networkinput/test/sendKeyCode" and
                            call["payload"] == {"keyCode": 113}]

                self.assertEqual(len(mute("ON")), 1, "muting presses the key once")
                self.assertEqual(len(mute("ON")), 1, "an unchanged state presses nothing")
                self.assertEqual(len(mute("OFF")), 2, "unmuting presses it again")
                self.assertEqual(len(mute("OFF")), 2, "an unchanged state presses nothing")
            finally:
                self.stop_control_daemon(process)

    def test_native_stats_piccap(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        fixture = json.loads((Path(__file__).parent / "fixtures/system-metrics.json").read_text())
        token = "stats-extras-token"

        def run(mode, installPiccap, check):
            publicPort = unused_port_pair()
            nodePort = unused_port_pair((publicPort, publicPort + 1))
            with tempfile.TemporaryDirectory(prefix="nativetv-native-stats-extras-") as folder:
                root = Path(folder)
                (root / "assets/screensavers").mkdir(parents=True)
                (root / "proc/net").mkdir(parents=True)
                (root / "system/etc").mkdir(parents=True)
                (root / "system/etc/issue").write_text("webOS TV 4.4.3\n")
                if installPiccap:
                    (root / "system/media/developer/apps/usr/palm/applications/org.webosbrew.piccap").mkdir(parents=True)
                (root / "native-system.json").write_text(json.dumps(fixture["expected"]))
                (root / "config.json").write_text(json.dumps({
                    "host": "127.0.0.1", "port": publicPort, "token": token, "allowControl": True}))
                environment = os.environ.copy()
                environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
                environment["TVWEB_DATA_DIR"] = str(root / "data")
                environment["TVWEB_PROXY_SECRET"] = "stats-extras-secret-0123456789abcdef"
                environment["TVWEB_NATIVE_STATS"] = "1"
                environment["TVWEB_STATS_SYSTEM_JSON"] = str(root / "native-system.json")
                environment["NATIVETV_FAKE_LUNA_MODE"] = mode
                process = subprocess.Popen(
                    [str(binary), "--config", str(root / "config.json"),
                     "--heartbeat", str(root / "cleantv.beat"), "--workers", "4", "--listen",
                     "--node-port", str(nodePort), "--assets-root", str(root / "assets"),
                     "--proc-root", str(root / "proc"), "--system-root", str(root / "system")],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

                def stats():
                    req = Request("http://127.0.0.1:%d/api/stats" % publicPort,
                                  headers={"Authorization": "Bearer " + token})
                    try:
                        with urlopen(req, timeout=30) as response:
                            return json.loads(response.read())
                    except HTTPError as error:
                        self.fail("stats %d: %s" % (error.code, error.read()[:300]))

                try:
                    deadline = time.monotonic() + 8
                    while time.monotonic() < deadline and process.poll() is None:
                        try:
                            req = Request("http://127.0.0.1:%d/api/caps" % publicPort,
                                          headers={"Authorization": "Bearer " + token})
                            with urlopen(req, timeout=2):
                                break
                        except (OSError, URLError):
                            time.sleep(0.03)
                    self.assertIsNone(process.poll(), "daemon exited early")
                    check(stats)
                finally:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                        try:
                            process.communicate(timeout=6)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.communicate(timeout=3)

        def piccap(stats):
            seen = stats()
            self.assertIn("running", seen.get("piccapCapture", {}),
                          "an installed, answering PicCap shows its row")

        run("piccap", True, piccap)

        def piccapAbsent(stats):
            self.assertNotIn("piccapCapture", stats())

        run("piccap", False, piccapAbsent)

    def test_native_power_timer_writes(self):
        # test/test-timers.js: LG's On and Off Timers, as written through /api/control.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "power-timer-token"
        c2 = {"onTimerEnable": "on", "onTimerHour": "7", "onTimerMinute": "5",
              "onTimerWeekday": "62", "onTimerAppId": "com.webos.app.livetv",
              "onTimerChannel": "noChannel", "autoOff2HourOnTimer": "on",
              "offTimerEnable": "off", "offTimerHour": "24", "offTimerMinute": "0",
              "offTimerWeekday": "0", "sleepTimer": "off"}
        untuned = {"onTimerEnable": "off", "onTimerAppId": "com.webos.app.livetv",
                   "onTimerChannel": "noChannel"}
        with tempfile.TemporaryDirectory(prefix="nativetv-native-timers-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            (assets / "screensavers").mkdir(parents=True)
            (root / "proc/net").mkdir(parents=True)
            (root / "system/etc").mkdir(parents=True)
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token, "allowControl": True}))
            details = root / "luna-details"
            stored = root / "stored.json"
            noHome = root / "no-home-app"
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "power-timer-secret-0123456789abcdef-0123"
            environment["NATIVETV_FAKE_LUNA_MODE"] = "quick-access"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            environment["NATIVETV_FAKE_TIME_SETTINGS_FILE"] = str(stored)
            environment["NATIVETV_FAKE_NO_HOME_APP"] = str(noHome)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(root / "proc"),
                 "--system-root", str(root / "system")],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

            def request(path, method="GET", payload=None):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path), method=method,
                              data=None if payload is None else json.dumps(payload).encode(),
                              headers={"Authorization": "Bearer " + token,
                                       "Content-Type": "application/json"})
                try:
                    with urlopen(req, timeout=20) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            def timer(value, settings, homeApp=True):
                stored.write_text(json.dumps(settings))
                if homeApp and noHome.exists():
                    noHome.unlink()
                if not homeApp:
                    noHome.write_text("")
                before = len(details.read_text().splitlines()) if details.exists() else 0
                status, body = request("/api/control", "POST", {"action": "powerTimer", "value": value})
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                calls = [json.loads(line) for line in details.read_text().splitlines()][before:] \
                    if details.exists() else []
                writes = [call["payload"]["settings"] for call in calls
                          if call["uri"] == "com.webos.service.settings/setSystemSettings"]
                return json.loads(body), writes

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        if request("/api/caps")[0] == 200:
                            break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")

                result, writes = timer({"timer": "off", "time": "23:30", "days": [0, 6]}, c2)
                self.assertEqual(result, {"ok": True})
                self.assertEqual(writes, [{"offTimerHour": "23", "offTimerMinute": "30",
                                           "offTimerWeekday": "65"}],
                                 "a timer that is off has its time and days stored, and stays off")
                result, writes = timer({"timer": "on", "time": "06:45"}, c2)
                self.assertEqual(writes, [{"onTimerEnable": "off"},
                                          {"onTimerHour": "6", "onTimerMinute": "45",
                                           "onTimerAppId": "com.webos.app.home"},
                                          {"onTimerEnable": "on"}],
                                 "a timer that is on is switched off, changed and on again")
                result, writes = timer({"timer": "off", "enabled": True}, c2)
                self.assertEqual(writes, [{"offTimerEnable": "off"}, {"offTimerEnable": "on"}],
                                 "switching a timer on arms it from off")
                result, writes = timer({"timer": "on", "enabled": False}, c2)
                self.assertEqual(writes, [{"onTimerEnable": "off"}],
                                 "switching a timer off is one write")
                result, writes = timer({"timer": "on", "enabled": True}, untuned)
                self.assertEqual(writes, [{"onTimerEnable": "off"},
                                          {"onTimerAppId": "com.webos.app.home"},
                                          {"onTimerEnable": "on"}],
                                 "Live TV with no channel turns the TV on to Home")
                result, writes = timer({"timer": "on", "enabled": True}, untuned, homeApp=False)
                self.assertEqual(writes, [{"onTimerEnable": "off"}, {"onTimerEnable": "on"}],
                                 "without a Home app (webOS 3-5) it is switched on as set")
                result, writes = timer({"timer": "on", "enabled": True},
                                       {"onTimerEnable": "off", "onTimerAppId": "com.webos.app.hdmi2",
                                        "onTimerChannel": "noChannel"})
                self.assertEqual(writes, [{"onTimerEnable": "off"}, {"onTimerEnable": "on"}],
                                 "an input already chosen is kept")
                for bad in ({"timer": "on", "time": "24:00"}, {"timer": "on", "time": "7"},
                            {"timer": "on", "days": [7]}, {"timer": "on", "days": "1"},
                            {"timer": "sleep", "enabled": True}, {"timer": "on"}):
                    result, writes = timer(bad, c2)
                    self.assertFalse(result["ok"], json.dumps(bad))
                    self.assertEqual(writes, [], "a refused timer writes nothing: " + json.dumps(bad))
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)

    def test_native_json_body_guards(self):
        # test/test-routes.js readJsonBody: content type, origin and JSON shape, before any action.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "body-guard-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-guards-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            (assets / "screensavers").mkdir(parents=True)
            (root / "proc/net").mkdir(parents=True)
            (root / "system/etc").mkdir(parents=True)
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token, "allowControl": True}))
            details = root / "luna-details"
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "body-guard-secret-0123456789abcdef-0123"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(root / "proc"),
                 "--system-root", str(root / "system")],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)

            def post(body, contentType="application/json", origin=None):
                headers = {"Authorization": "Bearer " + token}
                if contentType:
                    headers["Content-Type"] = contentType
                if origin:
                    headers["Origin"] = origin
                req = Request("http://127.0.0.1:%d/api/control" % publicPort, method="POST",
                              data=body, headers=headers)
                try:
                    with urlopen(req, timeout=20) as response:
                        return response.status, json.loads(response.read())
                except HTTPError as error:
                    return error.code, json.loads(error.read())

            def lunaCalls():
                # Volume calls only: the daemon makes start-up calls of its own meanwhile.
                lines = details.read_text().splitlines() if details.exists() else []
                return len([line for line in lines if "olume" in json.loads(line)["uri"]])

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        urlopen("http://127.0.0.1:%d/api/caps" % publicPort, timeout=2).read()
                        break
                    except (OSError, URLError, HTTPError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                good = json.dumps({"action": "volume", "value": 20}).encode()
                callsAtStart = lunaCalls()
                self.assertEqual(post(good, "text/plain"),
                                 (415, {"ok": False, "error": "Content-Type must be application/json"}))
                self.assertEqual(post(good, None)[0], 415, "a missing Content-Type is refused too")
                self.assertEqual(post(good, origin="http://evil-attacker.com"),
                                 (403, {"ok": False, "error": "cross-origin request refused"}))
                self.assertEqual(post(b"{ not valid json"),
                                 (400, {"ok": False, "error": "malformed JSON"}))
                self.assertEqual(post(b"12345"), (400, {"ok": False, "error": "malformed JSON"}),
                                 "JSON that is not an object is malformed")
                self.assertEqual(lunaCalls(), callsAtStart, "a refused body reaches nothing")
                origin = "http://127.0.0.1:%d" % publicPort
                status, answer = post(good, origin=origin)
                self.assertEqual(status, 200, answer)
                self.assertGreater(lunaCalls(), callsAtStart, "a good body is acted on")
                self.assertEqual(post(good, "application/json; charset=utf-8")[0], 200,
                                 "a charset on the Content-Type is allowed")
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)

    def test_native_services_keeper_runs_at_start_only_when_switched_on(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        for switchedOn in (False, True):
            publicPort = unused_port_pair()
            nodePort = unused_port_pair((publicPort, publicPort + 1))
            with tempfile.TemporaryDirectory(prefix="nativetv-native-keeper-") as folder:
                root = Path(folder)
                (root / "assets/screensavers").mkdir(parents=True)
                (root / "proc/net").mkdir(parents=True)
                systemRoot = root / "system"
                hookDirectory = systemRoot / "var/lib/webosbrew/init.d"
                hookDirectory.mkdir(parents=True)
                (systemRoot / "etc").mkdir()
                oldScript = hookDirectory / "20-services.sh"
                oldScript.write_text("#!/bin/sh\n")
                (root / "data").mkdir()
                disabledList = root / "data/disabled_services.json"
                disabledList.write_text(json.dumps(["alwaysready", "mycar"]))
                (root / "config.json").write_text(json.dumps({
                    "host": "127.0.0.1", "port": publicPort, "token": "keeper-token",
                    "allowControl": True}))
                environment = os.environ.copy()
                environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
                environment["TVWEB_DATA_DIR"] = str(root / "data")
                environment["TVWEB_PROXY_SECRET"] = "keeper-secret-0123456789abcdef-0123"
                if switchedOn:
                    environment["TVWEB_NATIVE_SERVICES"] = "1"
                process = subprocess.Popen(
                    [str(binary), "--config", str(root / "config.json"),
                     "--heartbeat", str(root / "cleantv.beat"), "--workers", "4", "--listen",
                     "--node-port", str(nodePort), "--assets-root", str(root / "assets"),
                     "--proc-root", str(root / "proc"), "--system-root", str(systemRoot)],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)
                try:
                    deadline = time.monotonic() + 8
                    while time.monotonic() < deadline and process.poll() is None:
                        if switchedOn and not oldScript.exists():
                            break
                        time.sleep(0.1)
                    time.sleep(0.5)
                    self.assertIsNone(process.poll(), "daemon exited early")
                    if switchedOn:
                        self.assertEqual(json.loads(disabledList.read_text()), ["mycar"],
                                         "the retired entry goes from the list")
                        self.assertFalse(oldScript.exists(), "the old init script goes")
                        self.assertTrue((hookDirectory / "20-cleantv-services").is_file(),
                                        "the boot hook is written")
                    else:
                        self.assertEqual(json.loads(disabledList.read_text()),
                                         ["alwaysready", "mycar"],
                                         "Node's module owns the list while the flag is off")
                        self.assertTrue(oldScript.exists())
                finally:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                        try:
                            process.communicate(timeout=6)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.communicate(timeout=3)
    def test_native_unknown_paths_are_a_404_without_node(self):
        # What Node ends its request handler with, answered with nothing behind the upstream.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "unknown-path-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-404-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            (assets / "screensavers").mkdir(parents=True)
            (root / "proc/net").mkdir(parents=True)
            (root / "system").mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token}))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "unknown-path-secret-0123456789abcdef"
            environment["TVWEB_NODE_FREE"] = "1"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(root / "proc"),
                 "--system-root", str(root / "system")],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def get(path, method="GET", auth=True):
                headers = {"Authorization": "Bearer " + token} if auth else {}
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path), method=method,
                              headers=headers)
                try:
                    with urlopen(req, timeout=6) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        if get("/api/caps")[0] == 200:
                            break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                for path, method in (("/api/nothing-here", "GET"), ("/nothing-here", "GET"),
                                     ("/assets/ui/missing.js", "GET"), ("/mqtt", "POST"),
                                     ("/icons/com.webos.app.home.png", "GET")):
                    status, body = get(path, method)
                    self.assertEqual(status, 404, path)
                    self.assertEqual(json.loads(body), {"ok": False, "error": "not found"}, path)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)

    def test_native_server_status_route(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "server-status-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-status-") as folder:
            root = Path(folder)
            config = root / "config.json"
            assets = root / "assets"
            systemRoot = root / "system"
            appDirectory = systemRoot / "usr/palm/applications/com.webos.app.screensaver"
            procRoot = root / "proc"
            (assets / "screensavers").mkdir(parents=True)
            appDirectory.mkdir(parents=True)
            (procRoot / "net").mkdir(parents=True)
            (systemRoot / "etc").mkdir(parents=True)
            (systemRoot / "etc/issue").write_text("webOS 12.0.0\n")
            (appDirectory / "appinfo.json").write_text(json.dumps({
                "id": "com.webos.app.screensaver", "type": "flutter", "main": "main"
            }))
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": False, "allowNetworkDebugger": True,
                "allowTileHiding": True, "allowExperimentalScreensavers": True,
                "prometheus": {"enabled": True}, "backup": {"daily": True},
                "ntp": {"server": " pool.ntp.org ", "port": 0}
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "server-status-secret-0123456789abcdef"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--proc-root", str(procRoot),
                 "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def get(path, method="GET"):
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path), method=method,
                              headers={"Authorization": "Bearer " + token})
                try:
                    with urlopen(req, timeout=4) as response:
                        return response.status, response.read()
                except HTTPError as error:
                    return error.code, error.read()

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        if get("/api/caps")[0] == 200:
                            break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")
                status, body = get("/api/update")
                self.assertEqual(status, 200, body.decode("utf-8", "replace"))
                result = json.loads(body)
                self.assertTrue(result["ok"])
                self.assertFalse(result["writable"])
                self.assertFalse(result["tvUpdatesBlocked"])
                self.assertTrue(result["allowNetworkDebugger"])
                self.assertTrue(result["prometheusEnabled"])
                self.assertEqual(result["ntpSettings"],
                                 {"server": "pool.ntp.org", "port": 123, "enabled": True})
                self.assertIsNone(result["ntp"])
                self.assertIsNone(result["syslog"])
                for key in ("devtools", "watchHistory"):
                    self.assertIn(key, result)
                self.assertEqual(result["daemon"]["port"], publicPort)
                self.assertEqual(result["daemon"]["pid"], process.pid)
                self.assertGreaterEqual(result["daemon"]["uptime"], 0)
                self.assertIsNone(result["daemon"]["heapUsed"])
                status, body = get("/api/update", method="HEAD")
                self.assertEqual((status, body), (200, b""))
                self.assertEqual(get("/api/update", method="DELETE")[0], 405)
                # Read-only routes answer a wrong method themselves, not through Node.
                for route in ("/api/cpu", "/api/processes", "/api/hdmi", "/api/logs",
                              "/api/lgsettings", "/api/oledcare", "/api/stats"):
                    status, body = get(route, method="DELETE")
                    self.assertEqual(status, 405, route + ": " + body.decode("utf-8", "replace"))

                # Settings saved after start show at once, as Node's live config did.
                saved = json.loads(config.read_text())
                saved["prometheus"] = {"enabled": False}
                saved["allowNetworkDebugger"] = False
                replacement = root / "config.json.next"
                replacement.write_text(json.dumps(saved))
                os.replace(replacement, config)
                result = json.loads(get("/api/update")[1])
                self.assertFalse(result["prometheusEnabled"])
                self.assertFalse(result["allowNetworkDebugger"])
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=3)
    def test_native_server_tab_controls(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "server-controls-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-native-server-tab-") as folder:
            root = Path(folder)
            config = root / "config.json"
            (root / "proc/net").mkdir(parents=True)
            (root / "system").mkdir()
            (root / "assets").mkdir()
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True, "allowPower": False, "allowOnWebos10": True,
                "mqtt": {"host": "keep.example"}
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "server-tab-secret-0123456789abcdef0"
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(root / "assets"), "--proc-root", str(root / "proc"),
                 "--system-root", str(root / "system")],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def control(action, value=None):
                req = Request("http://127.0.0.1:%d/api/control" % publicPort,
                              data=json.dumps({"action": action, "value": value}).encode(),
                              method="POST",
                              headers={"Authorization": "Bearer " + token,
                                       "Content-Type": "application/json"})
                with urlopen(req, timeout=15) as response:
                    return response.status, json.loads(response.read())

            def saved():
                return json.loads(config.read_text())

            try:
                deadline = time.monotonic() + 8
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        urlopen(Request("http://127.0.0.1:%d/api/caps" % publicPort), timeout=2)
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                self.assertIsNone(process.poll(), "daemon exited early")

                status, result = control("setPrometheusEnabled", "on")
                self.assertEqual(status, 200)
                self.assertTrue(result["ok"] and result["prometheusEnabled"])
                self.assertEqual(saved()["prometheus"], {"enabled": True})
                self.assertEqual(saved()["mqtt"], {"host": "keep.example"})
                self.assertFalse(control("setPrometheusEnabled", False)[1]["prometheusEnabled"])

                # NTP: a bad port and a bad host are refused, a good one is saved on.
                self.assertIn("1 to 65535", control("setNtpServer", "pool.ntp.org:99999")[1]["error"])
                self.assertIn("server name", control("setNtpServer", "not a host!")[1]["error"])
                self.assertNotIn("ntp", saved())
                result = control("setNtpServer", "time.example.org:124")[1]
                self.assertEqual(result["ntpSettings"],
                                 {"server": "time.example.org", "port": 124, "enabled": True})
                self.assertEqual(saved()["ntp"],
                                 {"server": "time.example.org", "port": 124, "enabled": True})
                self.assertFalse(control("setNtpEnabled", False)[1]["ntpSettings"]["enabled"])
                self.assertEqual(saved()["ntp"]["server"], "time.example.org")
                self.assertEqual(control("setNtpServer", "")[1]["ntpSettings"]["server"], "")

                result = control("setNetworkDebuggerAllowed", "true")[1]
                self.assertTrue(result["allowNetworkDebugger"])
                self.assertIs(saved()["allowNetworkDebugger"], True)

                # The dashboard port: range, a port in use, then a real change.
                for refused in ("", "abc", "12ab", "80", "1023", "65534", "9996", "9997", "9998",
                                "8080.5", "-8081", None):
                    result = control("setDashboardPort", refused)[1]
                    self.assertFalse(result["ok"], repr(refused))
                    self.assertIn("1024 to 65533", result["error"], repr(refused))
                with socket.socket() as taken:
                    taken.bind(("127.0.0.1", 0))
                    taken.listen(1)
                    self.assertIn("already using",
                                  control("setDashboardPort", taken.getsockname()[1])[1]["error"])
                self.assertEqual(saved()["port"], publicPort)
                self.assertNotIn("restarting", control("setDashboardPort", publicPort)[1])
                with socket.socket() as probe:
                    probe.bind(("127.0.0.1", 0))
                    freePort = probe.getsockname()[1]
                result = control("setDashboardPort", str(freePort))[1]
                self.assertTrue(result["restarting"])
                self.assertEqual(result["newPort"], freePort)
                self.assertEqual(saved()["port"], freePort)
                self.assertEqual(saved()["mqtt"], {"host": "keep.example"})

                # allowPower is off in this config.
                result = control("reboot")[1]
                self.assertFalse(result["ok"])
                self.assertIn("allowPower", result["error"])
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=3)
    def test_native_log_uploads_are_held_off(self):
        # LG's own start-up writes dbgLogUpload back on (a C5 on webOS 11.2, measured by
        # upstream Glasshouse): an off chosen on the Privacy tab is recorded, and written
        # again when a read finds it on.
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        token = "log-uploads-test-token"
        with tempfile.TemporaryDirectory(prefix="nativetv-log-uploads-") as folder:
            root = Path(folder)
            config = root / "config.json"
            details = root / "luna-details.jsonl"
            option = root / "option-settings.json"
            held = root / "data/lgsettings-held.json"
            for name in ("assets", "system", "proc", "data"):
                (root / name).mkdir()
            # LG has switched the debug log upload on again; the owner had it off.
            option.write_text(json.dumps({"dbgLogUpload": True, "faultLogUpload": False}))
            held.write_text(json.dumps({"dbgLogUpload": False}))
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True}))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root / "data")
            environment["TVWEB_PROXY_SECRET"] = "log-uploads-secret-0123456789abcdef"
            environment["TVWEB_HELD_SETTINGS_DELAY_MS"] = "300"
            environment["NATIVETV_FAKE_LUNA_MODE"] = "log-uploads"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
            environment["NATIVETV_FAKE_OPTION_SETTINGS_FILE"] = str(option)
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(root / "beat"),
                 "--workers", "4", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(root / "assets"), "--proc-root", str(root / "proc"),
                 "--system-root", str(root / "system")],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)

            def request(path, payload=None):
                data = None if payload is None else json.dumps(payload).encode("utf-8")
                headers = {"Authorization": "Bearer " + token}
                if data is not None:
                    headers["Content-Type"] = "application/json"
                req = Request("http://127.0.0.1:%d%s" % (publicPort, path), data=data,
                              method="GET" if data is None else "POST", headers=headers)
                try:
                    with urlopen(req, timeout=12) as response:
                        return response.status, json.loads(response.read())
                except HTTPError as error:
                    return error.code, json.loads(error.read())

            def writes():
                if not details.exists():
                    return []
                return [json.loads(line)["payload"] for line in details.read_text().splitlines()
                        if json.loads(line)["uri"] == "com.webos.service.settings/setSystemSettings"
                        and json.loads(line)["payload"].get("category") == "option"]

            try:
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline and process.poll() is None and not writes():
                    time.sleep(0.2)
                self.assertIsNone(process.poll(), "daemon exited early")
                self.assertEqual(writes(), [
                    {"category": "option", "settings": {"dbgLogUpload": False}}],
                    "the setting LG switched on again is written off, as the boolean LG stores, "
                    "and the one that is off is left alone")

                status, privacy = request("/api/privacy")
                self.assertEqual(status, 200, privacy)
                rows = {row["id"]: row for row in privacy["lgSettings"]}
                self.assertEqual(rows["dbgLogUpload"]["section"], "uploads")
                self.assertEqual(rows["dbgLogUpload"]["type"], "switch")
                self.assertIs(rows["dbgLogUpload"]["on"], True)
                self.assertIs(rows["faultLogUpload"]["on"], False)
                reports = [area for area in privacy["simple"]["areas"] if area["id"] == "reports"][0]
                self.assertEqual(
                    [(item["label"], item["action"], item["value"]) for item in reports["items"]
                     if item.get("action") == "lgSetting"],
                    [("Debug log upload is on", "lgSetting", {"id": "dbgLogUpload", "on": False})],
                    "the one-switch-off summary offers a log upload that is on")

                # Off is recorded with the TV taking it; on gives the setting back to LG.
                before = len(writes())
                status, body = request("/api/control", {
                    "action": "lgSetting", "value": {"id": "faultLogUpload", "on": False}})
                self.assertEqual((status, body), (200, {"ok": True}))
                self.assertEqual(writes()[before:], [
                    {"category": "option", "settings": {"faultLogUpload": False}}])
                self.assertEqual(json.loads(held.read_text()),
                                 {"dbgLogUpload": False, "faultLogUpload": False})
                status, body = request("/api/control", {
                    "action": "lgSetting", "value": {"id": "dbgLogUpload", "on": True}})
                self.assertEqual((status, body), (200, {"ok": True}))
                self.assertEqual(writes()[before + 1:], [
                    {"category": "option", "settings": {"dbgLogUpload": True}}])
                self.assertEqual(json.loads(held.read_text()), {"faultLogUpload": False},
                                 "switching it back on drops the record")
                # An ad switch is "on" or "off", and holds nothing.
                status, body = request("/api/control", {
                    "action": "lgSetting", "value": {"id": "homePromotion", "on": False}})
                self.assertEqual((status, body), (200, {"ok": True}))
                self.assertEqual(json.loads(held.read_text()), {"faultLogUpload": False})
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=3)
    def test_native_mqtt_shadow_publishes_retained_state_on_isolated_topics(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        secret = "mqtt-shadow-proxy-secret-0123456789abcdef"
        token = "mqtt-shadow-route-token"
        broker = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        broker.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        broker.bind(("127.0.0.1", 0))
        broker.listen(1)
        brokerPort = broker.getsockname()[1]
        broker.settimeout(1)
        brokerStop = threading.Event()
        brokerCondition = threading.Condition()
        brokerClient = {"socket": None}
        brokerMessages = []
        brokerErrors = []
        commandSent = {"volume": False}

        def readExact(connection, size):
            chunks = []
            remaining = size
            while remaining:
                chunk = connection.recv(remaining)
                if not chunk:
                    return None
                chunks.append(chunk)
                remaining -= len(chunk)
            return b"".join(chunks)

        def readPacket(connection):
            first = readExact(connection, 1)
            if not first:
                return None
            remaining = 0
            multiplier = 1
            for _ in range(4):
                encoded = readExact(connection, 1)
                if not encoded:
                    raise RuntimeError("truncated MQTT remaining length")
                remaining += (encoded[0] & 0x7f) * multiplier
                if not encoded[0] & 0x80:
                    break
                multiplier *= 128
            else:
                raise RuntimeError("invalid MQTT remaining length")
            body = readExact(connection, remaining)
            if body is None:
                raise RuntimeError("truncated MQTT packet")
            return first[0], body

        def brokerWorker():
            connection = None
            try:
                while not brokerStop.is_set():
                    try:
                        connection, _ = broker.accept()
                        break
                    except socket.timeout:
                        continue
                if connection is None:
                    return
                connection.settimeout(0.5)
                brokerClient["socket"] = connection
                packet = readPacket(connection)
                if not packet or packet[0] >> 4 != 1:
                    raise RuntimeError("native client did not send MQTT CONNECT")
                if b"migration_fixture_cleantv_native" not in packet[1]:
                    raise RuntimeError("native MQTT shadow client id was not isolated")
                connection.sendall(b"\x20\x02\x00\x00")
                while not brokerStop.is_set():
                    try:
                        packet = readPacket(connection)
                    except socket.timeout:
                        continue
                    if packet is None:
                        break
                    packetHeader, body = packet
                    packetType = packetHeader >> 4
                    if packetType == 3:
                        if len(body) < 2:
                            raise RuntimeError("truncated MQTT publish topic")
                        topicSize = (body[0] << 8) | body[1]
                        topicEnd = 2 + topicSize
                        if topicEnd > len(body):
                            raise RuntimeError("invalid MQTT publish topic length")
                        message = (body[2:topicEnd].decode("utf-8"),
                                   body[topicEnd:].decode("utf-8"),
                                   bool(packetHeader & 1))
                        with brokerCondition:
                            brokerMessages.append(message)
                            brokerCondition.notify_all()
                    elif packetType == 8:
                        if len(body) < 5:
                            raise RuntimeError("truncated MQTT subscribe packet")
                        packetId = body[:2]
                        topicSize = (body[2] << 8) | body[3]
                        topicEnd = 4 + topicSize
                        if topicEnd + 1 > len(body):
                            raise RuntimeError("invalid MQTT subscription topic length")
                        topic = body[4:topicEnd].decode("utf-8")
                        connection.sendall(b"\x90\x03" + packetId + b"\x00")
                        if topic == "migration/telemetry":
                            payload = b'{"app_id":"com.webos.app.home"}'
                            publishBody = (bytes([(len(topic) >> 8) & 0xff,
                                                  len(topic) & 0xff]) +
                                           topic.encode("utf-8") + payload)
                            if len(publishBody) >= 128:
                                raise RuntimeError("fixture MQTT publish is too large")
                            connection.sendall(b"\x31" + bytes([len(publishBody)]) +
                                               publishBody)
                        elif topic == "migration_native/command/#" and not commandSent["volume"]:
                            commandTopic = "migration_native/command/volume"
                            payload = b"37"
                            publishBody = (bytes([(len(commandTopic) >> 8) & 0xff,
                                                  len(commandTopic) & 0xff]) +
                                           commandTopic.encode("utf-8") + payload)
                            if len(publishBody) >= 128:
                                raise RuntimeError("fixture MQTT command is too large")
                            connection.sendall(b"\x30" + bytes([len(publishBody)]) +
                                               publishBody)
                            commandSent["volume"] = True
                    elif packetType == 12:
                        connection.sendall(b"\xd0\x00")
                    elif packetType == 14:
                        break
                    else:
                        raise RuntimeError("unexpected MQTT packet %d" % packetType)
            except OSError as error:
                if not brokerStop.is_set():
                    brokerErrors.append(str(error))
            except Exception as error:
                brokerErrors.append(str(error))
            finally:
                if connection is not None:
                    connection.close()

        brokerThread = threading.Thread(target=brokerWorker, daemon=True)
        brokerThread.start()
        with tempfile.TemporaryDirectory(prefix="nativetv-native-mqtt-shadow-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            assets.mkdir()
            systemFiles = {
                "proc/lg/pm/temperature": "48\n",
                "proc/lg/pe/hdr_status": "VPQ_PQ_MODE_INFO=\n",
                "proc/lg/hdmi20/port0/status": "",
                "proc/lg/base/chip_name": "O22\n",
                "proc/lg/sys/status": "gpu pll out: 550000000\n",
                "mnt/lg/cmn_data/pnwash/completedOffRsCount": "1\n",
                "mnt/lg/cmn_data/pnwash/autoOffRsTime": "1\n",
                "mnt/lg/cmn_data/mrcu/mrcu1.info":
                    "Name = LGE MR24\nBattery = 80\n",
                "sys/block/mmcblk0/device/life_time": "0x01 0x01\n"
            }
            for relative, contents in systemFiles.items():
                path = systemRoot / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(contents)
            # An admin PIN is set. A broker message has no admin session to send, and MQTT
            # commands do not ask for one (docs/administration/security.md).
            (root / "admin-pin.json").write_text(json.dumps({
                "salt": "00" * 16, "hash": "0" * 64, "iterations": 1}))
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowPower": True,
                "logging": {"level": "debug"},
                "mqtt": {
                    "enabled": True, "host": "127.0.0.1", "port": brokerPort,
                    "tls": False, "topicPrefix": "migration",
                    "telemetryIntervalMs": 1000
                },
                "device": {
                    "id": "migration_fixture", "name": "Migration Fixture",
                    "model": "webOS Fixture", "manufacturer": "LG Fixture",
                    "sw_version": "Fixture OS"
                }
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["TVWEB_NATIVE_STATE"] = "1"
            environment["TVWEB_NATIVE_MQTT_SHADOW"] = "1"
            environment["TVWEB_NATIVE_MQTT_DISCOVERY"] = "1"
            environment["NATIVETV_FAKE_LUNA_MODE"] = "mqtt-discovery"
            environment["NATIVETV_FAKE_LUNA_LOG"] = str(root / "luna.log")
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(root / "luna-details.jsonl")
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "8", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                env=environment)
            try:
                with brokerCondition:
                    ready = brokerCondition.wait_for(
                        lambda: any(message[0] == "migration_native/status" and
                                    message[1] == "online" and message[2]
                                    for message in brokerMessages) and
                        any(message[0] == "migration_native/state/application/remote" and
                            message[1].startswith('{"app_id":') and message[2]
                            for message in brokerMessages) and
                        any(message[0] ==
                            "migration_native/state/application/app_id" and message[2]
                            for message in brokerMessages) and
                        any(message[0] == "migration_native/telemetry" and
                            '"app_id":"com.webos.app.netflix"' in message[1] and
                            '"time":' in message[1] and
                            message[2] for message in brokerMessages) and
                        any(message[0] == "migration_legacy/telemetry" and
                            message[1] == '{"app_id":"com.webos.app.home"}' and
                            message[2] for message in brokerMessages) and
                        any(message[0] ==
                            "homeassistant_native/select/"
                            "migration_fixture_native/sound_mode/config" and message[1]
                            for message in brokerMessages) and
                        any(message[0] ==
                            "homeassistant_native/sensor/"
                            "migration_fixture_native/soc_temperature/config" and
                            message[1] for message in brokerMessages),
                        timeout=12)
                if not ready:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=8)
                    self.fail("native MQTT shadow did not publish retained state; "
                              "messages=%r errors=%r logs=%s" %
                              (brokerMessages, brokerErrors,
                               output[-6000:] + "\nLuna calls:\n" +
                               ((root / "luna.log").read_text()
                                if (root / "luna.log").exists() else "<none>")))
                def nativeTelemetryTimes():
                    times = set()
                    for message in brokerMessages:
                        if message[0] != "migration_native/telemetry" or not message[2]:
                            continue
                        try:
                            payload = json.loads(message[1])
                        except ValueError:
                            continue
                        if payload.get("app_id") == "com.webos.app.netflix" and \
                                isinstance(payload.get("time"), (int, float)):
                            times.add(payload["time"])
                    return times

                with brokerCondition:
                    periodic = brokerCondition.wait_for(
                        lambda: len(nativeTelemetryTimes()) >= 2, timeout=4)
                if not periodic:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=8)
                    nativeMessages = [message for message in brokerMessages
                                      if message[0] == "migration_native/telemetry"]
                    self.fail("native system telemetry did not refresh periodically; "
                              "messages=%r errors=%r logs=%s" %
                              (nativeMessages, brokerErrors, output[-6000:]))
                details = root / "luna-details.jsonl"
                routedVolume = False
                commandDeadline = time.monotonic() + 5
                while time.monotonic() < commandDeadline:
                    if details.exists():
                        for line in details.read_text().splitlines():
                            try:
                                call = json.loads(line)
                            except ValueError:
                                continue
                            if call.get("uri") == "com.webos.audio/setVolume" and \
                                    call.get("payload", {}).get("volume") == 37:
                                routedVolume = True
                                break
                    if routedVolume:
                        break
                    time.sleep(0.05)
                self.assertTrue(routedVolume,
                                "native MQTT volume command did not reach Luna")
                with brokerCondition:
                    self.assertTrue(all(
                        message[0].startswith("migration_native/") or
                        message[0].startswith("migration_legacy/") or
                        message[0].startswith("homeassistant_native/")
                        for message in brokerMessages),
                        "shadow client wrote into a live Node topic prefix")
                    self.assertTrue(any(message[0] ==
                                        "migration_native/state/application/app_id"
                                        for message in brokerMessages))
                    self.assertTrue(any(message[0] == "migration_legacy/telemetry" and
                                        message[1] == '{"app_id":"com.webos.app.home"}' and
                                        message[2] for message in brokerMessages),
                                    "retained legacy telemetry was not mirrored to shadow")
                    nativeTelemetryMessage = next(message for message in brokerMessages
                                                  if message[0] == "migration_native/telemetry" and
                                                  '"app_id":"com.webos.app.netflix"' in
                                                  message[1] and '"time":' in message[1] and
                                                  message[2])
                    nativeTelemetry = json.loads(nativeTelemetryMessage[1])
                    self.assertEqual(nativeTelemetry["tvwebVersion"], BUILT_VERSION)
                    self.assertEqual(nativeTelemetry["device"]["name"],
                                     "Migration Fixture")
                    self.assertEqual(nativeTelemetry["app_id"],
                                     "com.webos.app.netflix")
                    self.assertIsInstance(nativeTelemetry["time"], (int, float))
                    configMessage = next(message for message in brokerMessages
                                         if message[0] ==
                                         "homeassistant_native/sensor/"
                                         "migration_fixture_native/soc_temperature/config" and
                                         message[1])
                    configPayload = json.loads(configMessage[1])
                    self.assertEqual(configPayload["state_topic"],
                                     "migration_native/telemetry")
                    device = configPayload["device"]
                    self.assertEqual(device["identifiers"], ["migration_fixture_native"])
                    self.assertEqual(device["name"], "Migration Fixture")
                    self.assertEqual(device["model"], "webOS Fixture")
                    self.assertEqual(device["manufacturer"], "LG Fixture")
                    self.assertEqual(device["sw_version"], "Fixture OS")
                    appMessage = next(message for message in brokerMessages
                                      if message[0] ==
                                      "homeassistant_native/select/"
                                      "migration_fixture_native/app/config" and message[1])
                    appConfig = json.loads(appMessage[1])
                    self.assertEqual(appConfig["options"],
                                     ["Netflix", "YouTube", "Settings"])
                    self.assertIn('"app_colors":{"netflix":"#aabbcc"}',
                                  appConfig["json_attributes_template"])
                    modeMessage = next(message for message in brokerMessages
                                       if message[0] ==
                                       "homeassistant_native/select/"
                                       "migration_fixture_native/picture_mode/config" and
                                       message[1])
                    self.assertEqual(json.loads(modeMessage[1])["options"], ["HDR Game"])
                    soundMessage = next(message for message in brokerMessages
                                         if message[0] ==
                                         "homeassistant_native/select/"
                                         "migration_fixture_native/sound_output/config" and
                                         message[1])
                    self.assertEqual(json.loads(soundMessage[1])["options"], [
                        "TV Speaker", "Optical", "HDMI ARC", "Bluetooth",
                        "TV Speaker + Bluetooth", "Line Out", "Headphone / AUX",
                        "TV Speaker + Headphone", "Mobile Phone"])
                    soundModeMessage = next(message for message in brokerMessages
                        if message[0] == "homeassistant_native/select/"
                        "migration_fixture_native/sound_mode/config" and message[1])
                    self.assertEqual(json.loads(soundModeMessage[1])["options"], [
                        "Standard", "Cinema"])
                    timerTopic = ("homeassistant_native/switch/"
                                  "migration_fixture_native/on_timer/config")
                    timerMessages = [message for message in brokerMessages
                                     if message[0] == timerTopic and message[2]]
                    self.assertTrue(timerMessages,
                                    "native discovery did not clear unsupported On Timer")
                    self.assertEqual(timerMessages[-1][1], "",
                                     "unsupported On Timer should not be announced")

                thermalTopic = ("homeassistant_native/sensor/"
                                "migration_fixture_native/soc_temperature/config")
                beforeThermalChange = len(brokerMessages)
                (systemRoot / "proc/lg/pm/temperature").unlink()
                with brokerCondition:
                    thermalCleared = brokerCondition.wait_for(
                        lambda: any(message[0] == thermalTopic and not message[1] and
                                    message[2]
                                    for message in brokerMessages[beforeThermalChange:]),
                        timeout=5)
                self.assertTrue(
                    thermalCleared,
                    "native discovery did not clear an entity after its capability disappeared")

                # Home Assistant's Power Off button, with the admin PIN set.
                powerOffTopic = b"migration_native/command/powerOff"
                publishBody = (bytes([(len(powerOffTopic) >> 8) & 0xff,
                                      len(powerOffTopic) & 0xff]) +
                               powerOffTopic + b"PRESS")
                brokerClient["socket"].sendall(b"\x30" + bytes([len(publishBody)]) +
                                               publishBody)
                routedPowerOff = False
                commandDeadline = time.monotonic() + 5
                while time.monotonic() < commandDeadline and not routedPowerOff:
                    for line in details.read_text().splitlines():
                        try:
                            call = json.loads(line)
                        except ValueError:
                            continue
                        if call.get("uri") == "com.webos.service.tvpower/power/powerOff":
                            routedPowerOff = True
                            break
                    time.sleep(0.05)
                self.assertTrue(routedPowerOff,
                                "an MQTT power off was refused for want of an admin session")
                self.assertFalse(brokerErrors, "fake broker failed: %s" % brokerErrors)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=8)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)
                brokerStop.set()
                broker.close()
                if brokerClient["socket"] is not None:
                    try:
                        brokerClient["socket"].shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                brokerThread.join(timeout=3)

    def test_native_mqtt_production_uses_live_identity_topics_and_status(self):
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        nodePort = unused_port_pair((publicPort, publicPort + 1))
        secret = "mqtt-production-proxy-secret-0123456789abcdef"
        token = "mqtt-production-route-token"
        broker = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        broker.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        broker.bind(("127.0.0.1", 0))
        broker.listen(1)
        brokerPort = broker.getsockname()[1]
        broker.settimeout(1)
        brokerStop = threading.Event()
        brokerCondition = threading.Condition()
        brokerClient = {"socket": None}
        brokerMessages = []
        subscriptions = []
        brokerErrors = []
        commandSent = {"volume": False}
        nodeEvents = []
        process = None

        def readExact(connection, size):
            chunks = []
            remaining = size
            while remaining:
                chunk = connection.recv(remaining)
                if not chunk:
                    return None
                chunks.append(chunk)
                remaining -= len(chunk)
            return b"".join(chunks)

        def readPacket(connection):
            first = readExact(connection, 1)
            if not first:
                return None
            remaining = 0
            multiplier = 1
            for _ in range(4):
                encoded = readExact(connection, 1)
                if not encoded:
                    raise RuntimeError("truncated MQTT remaining length")
                remaining += (encoded[0] & 0x7f) * multiplier
                if not encoded[0] & 0x80:
                    break
                multiplier *= 128
            else:
                raise RuntimeError("invalid MQTT remaining length")
            body = readExact(connection, remaining)
            if body is None:
                raise RuntimeError("truncated MQTT packet")
            return first[0], body

        def brokerWorker():
            connection = None
            try:
                while not brokerStop.is_set():
                    try:
                        connection, _ = broker.accept()
                        break
                    except socket.timeout:
                        continue
                if connection is None:
                    return
                connection.settimeout(0.5)
                brokerClient["socket"] = connection
                packet = readPacket(connection)
                if not packet or packet[0] >> 4 != 1:
                    raise RuntimeError("native client did not send MQTT CONNECT")
                body = packet[1]
                if len(body) < 12:
                    raise RuntimeError("truncated MQTT CONNECT body")
                clientIdLength = (body[10] << 8) | body[11]
                clientId = body[12:12 + clientIdLength].decode("utf-8")
                if clientId != "migration_fixture_cleantv":
                    raise RuntimeError("production client ID was not preserved: %r" % clientId)
                connection.sendall(b"\x20\x02\x00\x00")
                while not brokerStop.is_set():
                    try:
                        packet = readPacket(connection)
                    except socket.timeout:
                        continue
                    if packet is None:
                        break
                    packetHeader, body = packet
                    packetType = packetHeader >> 4
                    if packetType == 3:
                        if len(body) < 2:
                            raise RuntimeError("truncated MQTT publish topic")
                        topicSize = (body[0] << 8) | body[1]
                        topicEnd = 2 + topicSize
                        if topicEnd > len(body):
                            raise RuntimeError("invalid MQTT publish topic length")
                        message = (body[2:topicEnd].decode("utf-8"),
                                   body[topicEnd:].decode("utf-8"),
                                   bool(packetHeader & 1))
                        with brokerCondition:
                            brokerMessages.append(message)
                            brokerCondition.notify_all()
                    elif packetType == 8:
                        if len(body) < 5:
                            raise RuntimeError("truncated MQTT SUBSCRIBE packet")
                        packetId = body[:2]
                        offset = 2
                        granted = 0
                        while offset + 2 <= len(body):
                            topicSize = (body[offset] << 8) | body[offset + 1]
                            offset += 2
                            if offset + topicSize + 1 > len(body):
                                raise RuntimeError("invalid MQTT subscription topic")
                            topic = body[offset:offset + topicSize].decode("utf-8")
                            subscriptions.append(topic)
                            offset += topicSize + 1
                            granted += 1
                        connection.sendall(b"\x90" + bytes([2 + granted]) +
                                           packetId + bytes([0] * granted))
                        if "migration/command/#" in subscriptions and not commandSent["volume"]:
                            topic = "migration/command/volume"
                            payload = b"37"
                            publishBody = (bytes([(len(topic) >> 8) & 0xff,
                                                  len(topic) & 0xff]) +
                                           topic.encode("utf-8") + payload)
                            connection.sendall(b"\x30" + bytes([len(publishBody)]) +
                                               publishBody)
                            commandSent["volume"] = True
                    elif packetType == 12:
                        connection.sendall(b"\xd0\x00")
                    elif packetType == 14:
                        break
                    else:
                        raise RuntimeError("unexpected MQTT packet %d" % packetType)
            except OSError as error:
                if not brokerStop.is_set():
                    brokerErrors.append(str(error))
            except Exception as error:
                brokerErrors.append(str(error))
            finally:
                if connection is not None:
                    connection.close()

        class NodeCaptureHandler(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                try:
                    event = json.loads(self.rfile.read(length).decode("utf-8"))
                except (ValueError, UnicodeDecodeError):
                    self.send_error(400)
                    return
                nodeEvents.append(event)
                self.send_response(204)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *_args):
                pass

        brokerThread = threading.Thread(target=brokerWorker, daemon=True)
        brokerThread.start()
        node = HTTPServer(("127.0.0.1", nodePort), NodeCaptureHandler)
        nodeThread = threading.Thread(target=node.serve_forever, daemon=True)
        nodeThread.start()

        with tempfile.TemporaryDirectory(prefix="nativetv-native-mqtt-production-") as folder:
            root = Path(folder)
            config = root / "config.json"
            heartbeat = root / "cleantv.beat"
            assets = root / "assets"
            systemRoot = root / "system"
            assets.mkdir()
            for relative, contents in {
                "proc/lg/pm/temperature": "48\n",
                "proc/lg/pe/hdr_status": "VPQ_PQ_MODE_INFO=\n",
                "proc/lg/hdmi20/port0/status": "",
                "proc/lg/base/chip_name": "O22\n",
                "proc/lg/sys/status": "gpu pll out: 550000000\n",
                "mnt/lg/cmn_data/pnwash/completedOffRsCount": "1\n",
                "mnt/lg/cmn_data/pnwash/autoOffRsTime": "1\n",
                "mnt/lg/cmn_data/mrcu/mrcu1.info": "Name = LGE MR24\nBattery = 80\n",
                "sys/block/mmcblk0/device/life_time": "0x01 0x01\n",
                "etc/issue": "webOS TV 4.4.3\n",
                "media/developer/apps/usr/palm/applications/org.webosbrew.piccap/appinfo.json": "{}",
                "proc/net/dev": "Inter-|   Receive |  Transmit\n face |bytes packets errs drop "
                                "fifo frame compressed multicast|bytes packets errs drop fifo colls "
                                "carrier compressed\n  eth0: 1000 10 0 0 0 0 0 0 2000 20 0 0 0 0 0 0\n",
                "sys/class/net/eth0/address": "A8:23:FE:11:22:33\n"
            }.items():
                path = systemRoot / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(contents)
            config.write_text(json.dumps({
                "host": "127.0.0.1", "port": publicPort, "token": token,
                "allowControl": True,
                "mqtt": {"enabled": True, "host": "127.0.0.1", "port": brokerPort,
                         "topicPrefix": "migration", "telemetryIntervalMs": 1000},
                "device": {"id": "migration_fixture", "name": "Migration Fixture"}
            }))
            environment = os.environ.copy()
            environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
            environment["TVWEB_DATA_DIR"] = str(root)
            environment["TVWEB_PROXY_SECRET"] = secret
            environment["TVWEB_NATIVE_STATE"] = "1"
            environment["TVWEB_NATIVE_MQTT_PRODUCTION"] = "1"
            environment.pop("TVWEB_NATIVE_MQTT_SHADOW", None)
            environment.pop("TVWEB_NATIVE_MQTT_DISCOVERY", None)
            environment["NATIVETV_FAKE_LUNA_MODE"] = "mqtt-discovery"
            environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(root / "luna-details.jsonl")
            process = subprocess.Popen(
                [str(binary), "--config", str(config), "--heartbeat", str(heartbeat),
                 "--workers", "8", "--listen", "--node-port", str(nodePort),
                 "--assets-root", str(assets), "--system-root", str(systemRoot)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)
            try:
                deadline = time.monotonic() + 12
                ready = False
                while time.monotonic() < deadline and process.poll() is None:
                    try:
                        request = Request("http://127.0.0.1:%d/api/caps" % publicPort,
                                          headers={"Authorization": "Bearer " + token})
                        response = urlopen(request, timeout=1)
                        response.read()
                        ready = True
                        break
                    except (OSError, URLError):
                        time.sleep(0.03)
                if not ready:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=8)
                    self.fail("native MQTT production daemon did not start:\n" + output[-4000:])

                with brokerCondition:
                    published = brokerCondition.wait_for(
                        lambda: any(message[0] == "migration/status" and
                                    message[1] == "online" and message[2]
                                    for message in brokerMessages) and
                        any(message[0] == "migration/telemetry" and
                            '"app_id":"com.webos.app.netflix"' in message[1] and
                            '"time":' in message[1] and message[2]
                            for message in brokerMessages) and
                        any(message[0] ==
                            "homeassistant/select/migration_fixture/sound_mode/config" and
                            message[1] for message in brokerMessages), timeout=12)
                if not published:
                    if process.poll() is None:
                        process.send_signal(signal.SIGTERM)
                    output, _ = process.communicate(timeout=8)
                    self.fail("native MQTT production topics were not published; "
                              "messages=%r errors=%r logs=%s" %
                              (brokerMessages, brokerErrors, output[-5000:]))

                details = root / "luna-details.jsonl"
                commandDeadline = time.monotonic() + 5
                routedVolume = False
                while time.monotonic() < commandDeadline:
                    if details.exists():
                        calls = [json.loads(line) for line in details.read_text().splitlines()]
                        routedVolume = any(call.get("uri") == "com.webos.audio/setVolume" and
                                           call.get("payload", {}).get("volume") == 37
                                           for call in calls)
                    if routedVolume:
                        break
                    time.sleep(0.05)
                self.assertTrue(routedVolume, "production MQTT command did not reach Luna")
                statusDeadline = time.monotonic() + 4
                while time.monotonic() < statusDeadline and not any(
                        event.get("type") == "mqtt-status" and
                        event.get("status", {}).get("state") == "connected" and
                        event.get("status", {}).get("lastPublishMs", 0) > 0
                        for event in nodeEvents):
                    time.sleep(0.05)
                self.assertTrue(any(
                    event.get("type") == "mqtt-status" and
                    event.get("status", {}).get("state") == "connected" and
                    event.get("status", {}).get("lastPublishMs", 0) > 0
                    for event in nodeEvents),
                    "native MQTT connection and publish status did not reach Node")
                self.assertIn("migration/command/#", subscriptions)
                self.assertNotIn("migration/telemetry", subscriptions,
                                 "production mode must not subscribe to Node telemetry")
                self.assertTrue(all(
                    message[0].startswith("migration/") or
                    message[0].startswith("homeassistant/")
                    for message in brokerMessages),
                    "production MQTT wrote isolated shadow or legacy topics")
                discovery = json.loads(next(message[1] for message in brokerMessages
                                            if message[0] ==
                                            "homeassistant/select/migration_fixture/sound_mode/config" and
                                            message[1]))
                self.assertEqual(discovery["state_topic"], "migration/telemetry")
                self.assertEqual(discovery["device"]["identifiers"], ["migration_fixture"])
                self.assertEqual(discovery["device"]["connections"], [["mac", "a8:23:fe:11:22:33"]],
                                 "the TV's network address goes into the device record")
                # The device record carries what the stats read detected (the model
                # and firmware the TV reports), not the placeholders.
                latestDiscovery = json.loads(next(
                    message[1] for message in reversed(brokerMessages)
                    if message[0] == "homeassistant/select/migration_fixture/sound_mode/config" and
                    message[1]))
                self.assertEqual(latestDiscovery["device"]["model"], "OLED65B3PUA")
                self.assertEqual(latestDiscovery["device"]["sw_version"], "33.31.75")
                self.assertEqual(latestDiscovery["device"]["name"], "Migration Fixture")
                # The sensors the TV has are offered. (Node behind the daemon withheld
                # them on a B3 only because it had no system snapshot when it published.)
                for entity in ("sensor/migration_fixture/soc_temperature",
                               "sensor/migration_fixture/flash_wear",
                               "sensor/migration_fixture/remote_battery"):
                    self.assertTrue(any(
                        message[0] == "homeassistant/%s/config" % entity and message[1]
                        for message in brokerMessages), entity + " is not offered")
                # What Node does not publish: the daemon's player snapshot is no state
                # topic; and the retained release state of servers before this one is cleared.
                self.assertFalse(any(message[0].startswith("migration/state/media/")
                                     for message in brokerMessages),
                                 "the internal media snapshot reached the broker")
                self.assertIn(("migration/update", "", True), brokerMessages)
                # PicCap answers: its switch exists and reads its own retained topic.
                self.assertTrue(any(
                    message[0] == "homeassistant/switch/migration_fixture/piccap/config" and message[1]
                    for message in brokerMessages), "the PicCap switch needs PicCap to answer")
                self.assertIn(("migration/state/piccap/power", "OFF", True), brokerMessages)
                # The whole stats read, as Node's publishTelemetry made it: what
                # Home Assistant's entities read, and not the parts nothing reads.
                telemetry = json.loads(next(
                    message[1] for message in reversed(brokerMessages)
                    if message[0] == "migration/telemetry" and '"capabilities"' in message[1]))
                for key in ("capabilities", "device", "hardware", "inputs", "lgs", "tvOff", "watch",
                            "volume_control", "signal_format", "picture_engine", "load", "mem"):
                    self.assertIn(key, telemetry, "telemetry lacks " + key)
                self.assertFalse(telemetry["tvOff"])
                self.assertEqual(telemetry["piccap"], {"power": False})
                for key in ("apps", "temps", "cpuTimes"):
                    self.assertNotIn(key, telemetry, "telemetry carries " + key)

                # Uninstall: Node asks the daemon, which owns the connection, to
                # clear every retained topic and disconnect cleanly.
                refused = Request("http://127.0.0.1:%d/_internal/mqtt/forget" % publicPort,
                                  data=b"", method="POST")
                with self.assertRaises(HTTPError) as denied:
                    urlopen(refused, timeout=5)
                self.assertEqual(denied.exception.code, 403)
                forgotten = json.loads(urlopen(Request(
                    "http://127.0.0.1:%d/_internal/mqtt/forget" % publicPort, data=b"",
                    method="POST", headers={"X-NativeTv-Proxy-Secret": secret}),
                    timeout=10).read().decode("utf-8"))
                self.assertTrue(forgotten["ok"])
                self.assertGreater(forgotten["cleared"], 50)
                cleared = {message[0] for message in brokerMessages if message[1] == "" and message[2]}
                for topic in ("migration/telemetry", "migration/status",
                              "homeassistant/select/migration_fixture/sound_mode/config"):
                    self.assertIn(topic, cleared, "retained topic not cleared: " + topic)
                brokerThread.join(timeout=5)
                self.assertFalse(brokerThread.is_alive(), "the daemon did not disconnect cleanly")
                self.assertFalse(brokerErrors, "fake broker failed: %s" % brokerErrors)
            finally:
                if process is not None and process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.communicate(timeout=8)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.communicate(timeout=3)
                node.shutdown()
                node.server_close()
                brokerStop.set()
                broker.close()
                if brokerClient["socket"] is not None:
                    try:
                        brokerClient["socket"].shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                brokerThread.join(timeout=3)
                nodeThread.join(timeout=3)
    def _volume_ceiling_daemon(self, root, volume_ceiling, allow_control=True,
                               mode="state-groups"):
        """The daemon with no Node, on the stand-in TV (whose volume is 22) with its call log.
        The log's path is process.details, and the stand-in answers as `mode` says."""
        binary = Path(sys.argv[1]).resolve()
        fakeLuna = binary.parent / "native-fake-luna-send"
        publicPort = unused_port_pair()
        token = "volume-ceiling-token"
        assets = root / "assets"
        data = root / "data"
        (assets / "screensavers").mkdir(parents=True)
        (root / "proc/net").mkdir(parents=True)
        (root / "system").mkdir()
        data.mkdir()
        details = root / "luna-details.jsonl"
        config = root / "config.json"
        document = {"host": "127.0.0.1", "port": publicPort, "token": token,
                    "allowControl": allow_control}
        if volume_ceiling is not None:
            document["volumeCeiling"] = volume_ceiling
        config.write_text(json.dumps(document))
        environment = os.environ.copy()
        environment.pop("TVWEB_PROXY_SECRET", None)
        environment["TVWEB_NODE_FREE"] = "1"
        environment["TVWEB_LUNA_SEND"] = str(fakeLuna)
        environment["TVWEB_DATA_DIR"] = str(data)
        environment["NATIVETV_FAKE_LUNA_MODE"] = mode
        environment["NATIVETV_FAKE_LUNA_DETAILS"] = str(details)
        process = subprocess.Popen(
            [str(binary), "--config", str(config), "--heartbeat", str(root / "cleantv.beat"),
             "--workers", "4", "--listen", "--assets-root", str(assets),
             "--proc-root", str(root / "proc"), "--system-root", str(root / "system")],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=environment)
        process.details = details

        def request(path, method="GET", payload=None, headers=None, raw=None):
            sent = {"Authorization": "Bearer " + token, "Content-Type": "application/json"}
            sent.update(headers or {})
            body = raw if raw is not None else (None if payload is None else json.dumps(payload).encode())
            req = Request("http://127.0.0.1:%d%s" % (publicPort, path), method=method,
                          data=body, headers=sent)
            try:
                with urlopen(req, timeout=20) as response:
                    return response.status, response.read()
            except HTTPError as error:
                with error:
                    return error.code, error.read()

        deadline = time.monotonic() + 8
        while time.monotonic() < deadline and process.poll() is None:
            try:
                if request("/api/caps")[0] == 200:
                    break
            except (OSError, URLError):
                time.sleep(0.03)
        self.assertIsNone(process.poll(), "daemon exited early")

        def volumes():
            if not details.exists():
                return []
            calls = [json.loads(line) for line in details.read_text().splitlines() if line.strip()]
            return [call["payload"]["volume"] for call in calls
                    if call["uri"] == "com.webos.audio/setVolume"]

        def stop():
            if process.poll() is None:
                process.send_signal(signal.SIGTERM)
            try:
                return process.communicate(timeout=8)[0]
            except subprocess.TimeoutExpired:
                process.kill()
                return process.communicate(timeout=3)[0]

        return process, request, volumes, stop, config
    @staticmethod
    def _ime_calls(process):
        if not process.details.exists():
            return []
        calls = [json.loads(line) for line in process.details.read_text().splitlines() if line.strip()]
        return [(call["uri"].rsplit("/", 1)[-1], call["payload"]) for call in calls
                if call["uri"].startswith("com.webos.service.ime/")]
    def test_native_block_list_export_downloads_what_the_ad_blocker_blocks(self):
        with tempfile.TemporaryDirectory(prefix="nativetv-blocklist-export-") as folder:
            root = Path(folder)
            process, request, _volumes, stop, _config = self._volume_ceiling_daemon(root, None)
            port = json.loads((root / "config.json").read_text())["port"]
            try:
                def download(query, method="GET"):
                    req = Request("http://127.0.0.1:%d/api/adblock/export%s" % (port, query),
                                  method=method, headers={"Authorization": "Bearer volume-ceiling-token"})
                    try:
                        with urlopen(req, timeout=20) as response:
                            return response.status, dict(response.headers), response.read().decode()
                    except HTTPError as error:
                        with error:
                            return error.code, dict(error.headers), error.read().decode()

                # The ad blocker is off, so the ads level is what is exported.
                status, headers, text = download("?format=hosts")
                self.assertEqual(status, 200, text)
                self.assertTrue(headers["Content-Type"].startswith("text/plain"), headers)
                self.assertEqual(headers["Content-Disposition"],
                                 'attachment; filename="nativetv-blocklist-hosts.txt"')
                lines = text.splitlines()
                names = [line[len("0.0.0.0 "):] for line in lines[1:]]
                self.assertEqual(lines[0], "# Native Tv block list: %d names" % len(names))
                self.assertTrue(all(line.startswith("0.0.0.0 ") for line in lines[1:]), text[:300])
                self.assertEqual(len(set(names)), len(names), "no name twice")
                self.assertIn("ad.doubleclick.net", names)
                self.assertNotIn("lgtviot.com", names, "the ads level has no platform hosts")
                self.assertNotIn("snu.lge.com", names, "updates are not blocked, so not exported")

                status, _, text = download("?format=hosts&tier=full")
                self.assertEqual(status, 200, text)
                full = [line[len("0.0.0.0 "):] for line in text.splitlines()[1:]]
                self.assertIn("lgtviot.com", full)
                self.assertGreater(len(full), len(names))
                self.assertLessEqual(set(names), set(full))

                status, headers, text = download("?format=pihole")
                self.assertEqual(status, 200, text)
                self.assertEqual(headers["Content-Disposition"],
                                 'attachment; filename="nativetv-blocklist-pihole.txt"')
                self.assertEqual(text.splitlines()[1:], names)
                status, _, text = download("?format=adguard")
                self.assertEqual(status, 200, text)
                self.assertTrue(text.startswith("! Native Tv block list: "), text[:80])
                self.assertEqual(text.splitlines()[1:], ["||%s^" % name for name in names])

                for query in ("?format=csv", "?format=", "", "?tier=full"):
                    status, _, text = download(query)
                    self.assertEqual(status, 400, (query, text))
                    self.assertIn("format must be hosts, pihole or adguard", text)
                status, _, text = download("?format=hosts&tier=nonsense")
                self.assertEqual(status, 200, "an unknown tier means the current level")
                self.assertEqual(len(text.splitlines()) - 1, len(names))
                status, headers, text = download("?format=hosts", "HEAD")
                self.assertEqual(status, 200)
                self.assertEqual(text, "")
                status, body = request("/api/adblock/export?format=hosts", "POST", {})
                self.assertEqual(status, 405, body)
            finally:
                output = stop()
            self.assertEqual(process.returncode, 0, "shutdown was not clean:\n" + output)


if __name__ == "__main__":
    if sys.argv[1:] == ["--list-tests"]:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(DaemonRuntimeTests)
        for test in suite:
            print(test.id().rsplit(".", 1)[-1])
        sys.exit(0)
    unittest.main(argv=[sys.argv[0]] + sys.argv[2:])
