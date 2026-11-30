"""Start the packaged application with a fresh paused profile and check loopback."""

import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
from urllib.error import HTTPError
from urllib.request import Request, urlopen


def main():
    if len(sys.argv) != 2:
        raise SystemExit("Usage: appimage_smoke.py APPIMAGE")
    image = Path(sys.argv[1]).resolve(strict=True)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    with tempfile.TemporaryDirectory(prefix="inputetch-smoke-") as profile:
        folder = Path(profile) / "inputetch"
        folder.mkdir()
        path = folder / "settings.json"
        path.write_text(json.dumps({
            "obs": True, "desktop": False, "obs_port": port, "token": "a" * 48
        }), encoding="utf-8")
        env = dict(os.environ, XDG_CONFIG_HOME=profile, QT_QPA_PLATFORM="offscreen",
                   INPUTETCH_BUNDLED_QT="1", APPIMAGE_EXTRACT_AND_RUN="1",
                   INPUTETCH_SMOKE_MS="4000")
        url = f"http://127.0.0.1:{port}/"
        with subprocess.Popen([str(image), "--smoke-test"], env=env) as app:
            try:
                deadline = time.monotonic() + 20
                while time.monotonic() < deadline:
                    try:
                        with urlopen(url, timeout=0.5) as response:
                            assert b"Input Etch Overlay" in response.read()
                            assert "default-src 'none'" in response.headers["Content-Security-Policy"]
                            break
                    except OSError:
                        if app.poll() is not None:
                            raise RuntimeError(f"AppImage exited before the OBS page was available ({app.returncode})")
                        time.sleep(0.1)
                else:
                    raise RuntimeError("Timed out waiting for the OBS page")

                try:
                    urlopen(Request(url, headers={"Host": "foreign.invalid"}), timeout=1)
                except HTTPError as error:
                    assert error.code == 403
                else:
                    raise AssertionError("HTTP accepted an unexpected Host")
                with urlopen(url + "overlay.js", timeout=1) as response:
                    assert b"new WebSocket" in response.read()
                assert app.wait(timeout=8) == 0
            finally:
                if app.poll() is None:
                    app.kill()
    print("AppImage Qt startup, loopback HTTP and clean shutdown passed")


if __name__ == "__main__":
    main()
