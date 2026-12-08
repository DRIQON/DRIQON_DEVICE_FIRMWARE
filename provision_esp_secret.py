#!/usr/bin/env python3
"""Fetch or create an ESP secret, register it with the API, and emit a build header."""

import argparse
import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request
from pathlib import Path


ROOT = Path(__file__).resolve().parent
FLAVORS = {
    "development": {
        "api_base": "https://dev.driqon.in",
        "backend_secret_env": "ESP_DEV_SECRET",
        "secret_db": ".device_secrets.development.json",
    },
    "production": {
        "api_base": "https://api.driqon.in",
        "backend_secret_env": "ESP_SECRET",
        "secret_db": ".device_secrets.json",
    },
    "test": {
        "api_base_env": "DRIQON_TEST_API_BASE_URL",
        "backend_secret_env": "ESP_TEST_SECRET",
        "secret_db": ".device_secrets.test.json",
    },
}
GENERATED_HEADER = ROOT / "device_secret.generated.h"


def load_env_value(name: str) -> str:
    env_path = ROOT / ".env"
    if not env_path.is_file():
        raise RuntimeError(f"Missing {env_path}. Create it with {name}=<backend value>.")
    for line in env_path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            key, value = line.split("=", 1)
            if key.strip() == name:
                value = value.strip().strip('"').strip("'")
                if value:
                    return value
    raise RuntimeError(f"{name} is missing or empty in {env_path}.")


def choose_port(explicit_port: str | None) -> str:
    if explicit_port:
        return explicit_port
    result = subprocess.run(
        ["pio", "device", "list"], capture_output=True, text=True, check=False
    )
    if result.returncode:
        raise RuntimeError("Could not list serial devices. Pass the ESP port with -Port, e.g. -Port COM4.")
    device_blocks = re.split(r"\n\s*\n", result.stdout.strip())
    serial_adapter_markers = (
        "ch340",
        "ch341",
        "cp210",
        "ftdi",
        "usb-serial",
        "usb serial",
        "silicon labs",
    )
    adapter_ports = []
    all_ports = []
    for block in device_blocks:
        match = re.search(r"\bCOM\d+\b", block, re.IGNORECASE)
        if not match:
            continue
        port = match.group(0).upper()
        all_ports.append(port)
        details = block.lower()
        if "modem" not in details and any(marker in details for marker in serial_adapter_markers):
            adapter_ports.append(port)

    ports = sorted(set(adapter_ports or all_ports), key=str.lower)
    if not ports:
        raise RuntimeError("No serial ports were found. Connect the ESP and retry.")
    print("Available serial ports:")
    for index, port in enumerate(ports, start=1):
        print(f"  {index}. {port}")

    while True:
        choice = input("Select the ESP COM port by number or name: ").strip()
        if choice.isdigit() and 1 <= int(choice) <= len(ports):
            return ports[int(choice) - 1]
        matching_port = next((port for port in ports if port.lower() == choice.lower()), None)
        if matching_port:
            return matching_port
        print(f"Choose a number from 1 to {len(ports)}, or enter a listed COM port.")


def read_mac(port: str) -> str:
    platformio_home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path(os.environ.get("USERPROFILE", str(Path.home()))) / ".platformio"))
    packages = platformio_home / "packages"
    candidates = list(packages.glob("tool-esptoolpy/esptool.py"))
    if not candidates:
        raise RuntimeError("PlatformIO esptool.py was not found; run a PlatformIO build once, then retry.")

    # PlatformIO installs PySerial in its own virtual environment. The
    # system Python used to run this script may not have that dependency.
    python_candidates = [
        platformio_home / "penv" / "Scripts" / "python.exe",
        platformio_home / "penv" / "bin" / "python",
    ]
    esptool_python = next((path for path in python_candidates if path.is_file()), Path(sys.executable))
    command = [str(esptool_python), str(candidates[0]), "--chip", "esp8266", "--port", port, "read_mac"]
    result = subprocess.run(command, capture_output=True, text=True, check=False, timeout=45)
    output = result.stdout + "\n" + result.stderr
    if result.returncode:
        raise RuntimeError(f"Could not read ESP MAC on {port}. Check the connection and retry.\n{output.strip()}")
    match = re.search(r"MAC:\s*([0-9a-fA-F]{2}(?::[0-9a-fA-F]{2}){5})", output)
    if not match:
        raise RuntimeError(f"esptool did not report a MAC address for {port}.\n{output.strip()}")
    return match.group(1).upper()


def request(api_base: str, method: str, url: str, backend_secret: str, body: dict | None = None):
    payload = json.dumps(body).encode("utf-8") if body is not None else None
    headers = {
        "X-ESP-Secret": backend_secret,
        "User-Agent": "DRIQON-ESP-Provisioner/1.0",
        "Accept": "application/json",
    }
    if payload is not None:
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=payload, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=20) as response:
            return response.status, json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as error:
        message = error.read().decode("utf-8", errors="replace")
        if error.code == 404:
            return 404, None
        ray_id = error.headers.get("CF-RAY", "not provided")
        raise RuntimeError(
            f"Backend returned HTTP {error.code}: {message} (Cloudflare Ray ID: {ray_id})"
        ) from error
    except urllib.error.URLError as error:
        raise RuntimeError(f"Could not reach {api_base}: {error.reason}") from error


def read_secret_db(secret_db: Path) -> dict[str, str]:
    if not secret_db.exists():
        return {}
    data = json.loads(secret_db.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise RuntimeError(f"{secret_db} must contain a JSON object keyed by MAC address.")
    return {str(mac).upper(): str(secret) for mac, secret in data.items()}


def save_secret_db(secret_db: Path, data: dict[str, str]) -> None:
    secret_db.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def emit_header(secret: str) -> None:
    escaped = secret.replace("\\", "\\\\").replace('"', '\\"')
    GENERATED_HEADER.write_text(
        "// Generated by provision_esp_secret.py; do not commit this file.\n"
        f'#define DRIQON_DEVICE_SECRET "{escaped}"\n',
        encoding="utf-8",
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--flavor", required=True, choices=FLAVORS)
    parser.add_argument("--port", help="ESP serial port, such as COM4; auto-detected if omitted")
    parser.add_argument("--port-output", help="Optional file to receive the selected upload port")
    args = parser.parse_args()

    try:
        flavor_config = FLAVORS[args.flavor]
        if "api_base" in flavor_config:
            api_base = flavor_config["api_base"]
        else:
            api_base = load_env_value(flavor_config["api_base_env"]).rstrip("/")
        backend_secret = load_env_value(flavor_config["backend_secret_env"])
        secret_db = ROOT / flavor_config["secret_db"]
        port = choose_port(args.port)
        if args.port_output:
            Path(args.port_output).write_text(port + "\n", encoding="utf-8")
        mac = read_mac(port)
        print(f"ESP MAC: {mac}")

        secrets_by_mac = read_secret_db(secret_db)
        secret = secrets_by_mac.get(mac)
        if secret:
            print("Using the saved secret for this ESP.")
        else:
            # Recover an existing server-side secret before creating a new one.
            status, response = request(api_base, "GET", f"{api_base}/esp-secret/{mac}", backend_secret)
            if status == 200:
                secret = response.get("secret", "")
                if len(secret) < 32:
                    raise RuntimeError("Backend returned a device secret shorter than 32 characters.")
                print("Using the existing backend secret for this ESP.")
            elif status == 404:
                import secrets

                secret = secrets.token_hex(16)
                print("Generated a new 32-character device secret.")

            if status == 404 or secret:
                status, _ = request(
                    api_base,
                    "POST",
                    f"{api_base}/esp-secret/submit",
                    backend_secret,
                    {"mac_address": mac, "secret": secret},
                )
                if status not in (200, 201, 204):
                    raise RuntimeError(f"Unexpected secret submission status: HTTP {status}")
                secrets_by_mac[mac] = secret
                save_secret_db(secret_db, secrets_by_mac)
                print("Device secret registered with the backend.")

        if len(secret) < 32:
            raise RuntimeError("Device secret must be at least 32 characters.")
        emit_header(secret)
        print(f"Generated firmware header: {GENERATED_HEADER.name}")
        return 0
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"ESP secret provisioning failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
