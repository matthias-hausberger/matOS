"""Device configuration store for local development (build-time secrets.defaults + Studio live push + Emulator Env).

The web Companion keeps its own settings in the browser; this store only backs the local Studio server."""

from __future__ import annotations

import hashlib
import json
import os
import socket
from typing import Any, Optional

import httpx

from firmware_store import DATA_DIR, ROOT_DIR

_STATE_DIR = DATA_DIR if os.environ.get("MATOS_DATA_DIR") else (ROOT_DIR / "server")
_STATE_DIR.mkdir(parents=True, exist_ok=True)
CONFIG_JSON = _STATE_DIR / "device_config.json"
EMULATOR_ENV_JSON = _STATE_DIR / "emulator_env.json"
SECRETS_DEFAULTS = ROOT_DIR / "firmware" / "matos" / "secrets.defaults"

DEFAULT_CONFIG: dict[str, Any] = {
    "wifi_ssid": "",
    "wifi_password": "",
    "wifi_networks": [],
    "companion_host": "192.168.4.1",
    "companion_port": 8765,
    "companion_audio_port": 8766,
    "ota_url": "http://192.168.4.1:8765/api/ota/matos.bin",
    "clockify_api_key": "",
    "clockify_workspace_id": "",
    "clockify_user_id": "",
    "clockify_project_id": "",
    "clockify_project_name": "No Project",
    "clockify_description": "Working on M5StickS3",
    "weather_location": "Vienna",
    "weather_lat": "48.2082",
    "weather_lon": "16.3738",
    "device_ip": "",
    "display_shake_wake": False,
    "clockify_keep_awake": False,
    "clockify_merge_min": 5,
    "display_off_bat_s": 60,
    "auto_off_bat_s": 300,
    "display_off_usb_s": 300,
    "auto_off_usb_s": 0,
    "charge_limit_pct": 100,
    "display_brightness_pct": 80,
    "radio_wifi": True,
    "radio_ble": True,
    "studio_wifi": True,
    "studio_ble": True,
    "wispr_enabled": False,
    "wispr_hotkey": "fn",
    "enabled_apps": ["matty", "clockify", "weather", "mic_ptt", "imu", "walkie", "games", "pomodoro"],
    "matty_hat": 0,
    "matty_color": 0,
    "matty_item": 0,
    "matty_sound": 1,
    "matty_time": 0,
    "matty_weather": 0,
    "matty_events": 1,
    "update_channel": "stable",
    "release_channel": "",
}

# Matty (stick-only live settings): key -> highest valid value (all start at 0)
MATTY_MAX = {
    "matty_hat": 6,
    "matty_color": 6,
    "matty_item": 4,
    "matty_sound": 3,
    "matty_time": 4,
    "matty_weather": 6,
    "matty_events": 2,
}

VALID_APP_IDS = ("matty", "clockify", "weather", "mic_ptt", "imu", "walkie", "games", "pomodoro")
VALID_RELEASE_CHANNELS = ("local", "stable", "beta", "alpha")


_APP_BIT_MAP = (
    (1 << 0, "clockify"),
    (1 << 1, "weather"),
    (1 << 2, "mic_ptt"),
    (1 << 3, "imu"),
    (1 << 4, "walkie"),
    (1 << 5, "games"),
    (1 << 6, "pomodoro"),
    (1 << 7, "matty"),
)


def _normalize_enabled_apps(raw: Any) -> list[str]:
    if isinstance(raw, int):
        return [aid for bit, aid in _APP_BIT_MAP if raw & bit]
    if isinstance(raw, list):
        seen: list[str] = []
        for item in raw:
            s = str(item).strip().lower()
            if s in VALID_APP_IDS and s not in seen:
                seen.append(s)
        return seen
    return list(VALID_APP_IDS)


def _interface_ipv4s() -> list[tuple[str, str]]:
    """(interface, ipv4) pairs from ifconfig/ip; empty if neither is available."""
    import re
    import subprocess

    out = ""
    for cmd in (["ifconfig"], ["/sbin/ifconfig"], ["ip", "-o", "-4", "addr"]):
        try:
            out = subprocess.run(cmd, capture_output=True, text=True, timeout=3).stdout
            if out:
                break
        except Exception:
            continue
    pairs: list[tuple[str, str]] = []
    iface = ""
    for line in out.splitlines():
        m = re.match(r"^(\w[\w.-]*):\s", line)
        if m and "inet " not in line:
            iface = m.group(1)
            continue
        m = re.search(r"^\d+:\s+(\S+)\s+inet\s+(\d+\.\d+\.\d+\.\d+)", line)
        if m:
            pairs.append((m.group(1), m.group(2)))
            continue
        m = re.search(r"\binet\s+(\d+\.\d+\.\d+\.\d+)", line)
        if m and iface:
            pairs.append((iface, m.group(1)))
    return pairs


def detect_lan_ip() -> str:
    """IPv4 of the physical LAN/Wi-Fi interface the stick can reach (never a VPN/tunnel such as utun*/tailscale)."""
    virtual = ("lo", "utun", "tun", "tap", "ppp", "ipsec", "gif", "stf", "awdl", "llw", "bridge", "vmnet", "docker", "veth", "tailscale", "wg", "zt")
    cands = [(i, ip) for i, ip in _interface_ipv4s() if not i.startswith(virtual) and not ip.startswith(("127.", "169.254."))]
    private = [(i, ip) for i, ip in cands if ip.startswith(("192.168.", "10.", "172.16.", "172.17.", "172.18.", "172.19.", "172.2", "172.30.", "172.31."))]
    for group in (private, cands):
        for prefix in ("en", "eth", "wlan", "wl"):
            for i, ip in group:
                if i.startswith(prefix):
                    return ip
        if group:
            return group[0][1]
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except Exception:
        return "192.168.4.1"


def _normalize_wifi_list(raw: Any, fallback_ssid: str, fallback_pass: str) -> list[dict[str, str]]:
    out: list[dict[str, str]] = []
    if isinstance(raw, list):
        for item in raw:
            if isinstance(item, dict) and str(item.get("ssid", "")).strip():
                out.append({
                    "ssid": str(item.get("ssid", "")).strip(),
                    "password": str(item.get("password", "")),
                })
    if not out and fallback_ssid:
        out.append({"ssid": fallback_ssid, "password": fallback_pass})
    return out[:6]


def load_device_config() -> dict[str, Any]:
    cfg: dict[str, Any] = dict(DEFAULT_CONFIG)
    cfg["wifi_networks"] = list(DEFAULT_CONFIG["wifi_networks"])
    if CONFIG_JSON.exists():
        try:
            saved = json.loads(CONFIG_JSON.read_text())
            if isinstance(saved, dict):
                for k in DEFAULT_CONFIG:
                    if k in saved and saved[k] is not None:
                        cfg[k] = saved[k]
        except Exception:
            pass
    cfg["wifi_networks"] = _normalize_wifi_list(
        cfg.get("wifi_networks"), str(cfg["wifi_ssid"]), str(cfg["wifi_password"])
    )
    if cfg["wifi_networks"]:
        cfg["wifi_ssid"] = cfg["wifi_networks"][0]["ssid"]
        cfg["wifi_password"] = cfg["wifi_networks"][0]["password"]
    cfg["companion_port"] = int(cfg.get("companion_port", 8765) or 8765)
    cfg["companion_audio_port"] = int(cfg.get("companion_audio_port", 8766) or 8766)
    if not cfg.get("companion_host") or cfg["companion_host"] == "192.168.4.1":
        lan_ip = detect_lan_ip()
        cfg["companion_host"] = lan_ip
        if cfg.get("ota_url", "").startswith("http://192.168.4.1:"):
            cfg["ota_url"] = f"http://{lan_ip}:{cfg['companion_port']}/api/ota/matos.bin"
    return cfg


def _escape_kconfig(val: str) -> str:
    return val.replace("\\", "\\\\").replace('"', '\\"')


def compute_flash_config_sha(cfg: Optional[dict[str, Any]] = None) -> str:
    """Deterministic 8-char hash of Flash/OTA Config-JSON (wifi, weather, clockify)."""
    if cfg is None:
        cfg = load_device_config()
    wifi_list = _normalize_wifi_list(
        cfg.get("wifi_networks"), str(cfg.get("wifi_ssid", "")), str(cfg.get("wifi_password", ""))
    )
    canonical = {
        "wifi": wifi_list,
        "weather": {
            "location": str(cfg.get("weather_location", "")),
            "lat": str(cfg.get("weather_lat", "")),
            "lon": str(cfg.get("weather_lon", "")),
        },
        "clockify": {
            "api_key": str(cfg.get("clockify_api_key", "")),
            "workspace_id": str(cfg.get("clockify_workspace_id", "")),
            "user_id": str(cfg.get("clockify_user_id", "")),
            "project_id": str(cfg.get("clockify_project_id", "")),
            "project_name": str(cfg.get("clockify_project_name", "")),
            "description": str(cfg.get("clockify_description", "")),
        },
    }
    raw = json.dumps(canonical, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(raw).hexdigest()[:8]


def _write_secrets_defaults(cfg: dict[str, Any]) -> None:
    if not SECRETS_DEFAULTS.parent.exists():
        return
    wifi_list = _normalize_wifi_list(
        cfg.get("wifi_networks"), str(cfg["wifi_ssid"]), str(cfg["wifi_password"])
    )
    wifi_list_json = json.dumps(wifi_list, separators=(",", ":"))
    cfg_sha = compute_flash_config_sha(cfg)
    lines = [
        "# Auto-generated by MatOS Studio (gitignored — do not commit!)",
        f'CONFIG_MATOS_CONFIG_SHA="{cfg_sha}"',
        f'CONFIG_MATOS_WIFI_SSID="{_escape_kconfig(str(cfg["wifi_ssid"]))}"',
        f'CONFIG_MATOS_WIFI_PASSWORD="{_escape_kconfig(str(cfg["wifi_password"]))}"',
        f'CONFIG_MATOS_WIFI_LIST="{_escape_kconfig(wifi_list_json)}"',
        f'CONFIG_MATOS_AUDIO_HOST="{_escape_kconfig(str(cfg["companion_host"]))}"',
        f'CONFIG_MATOS_AUDIO_PORT={int(cfg["companion_audio_port"])}',
        f'CONFIG_MATOS_OTA_URL="{_escape_kconfig(str(cfg["ota_url"]))}"',
        f'CONFIG_MATOS_CLOCKIFY_API_KEY="{_escape_kconfig(str(cfg["clockify_api_key"]))}"',
        f'CONFIG_MATOS_CLOCKIFY_WORKSPACE_ID="{_escape_kconfig(str(cfg["clockify_workspace_id"]))}"',
        f'CONFIG_MATOS_CLOCKIFY_USER_ID="{_escape_kconfig(str(cfg["clockify_user_id"]))}"',
        f'CONFIG_MATOS_CLOCKIFY_PROJECT_ID="{_escape_kconfig(str(cfg["clockify_project_id"]))}"',
        f'CONFIG_MATOS_CLOCKIFY_PROJECT_NAME="{_escape_kconfig(str(cfg["clockify_project_name"]))}"',
        f'CONFIG_MATOS_CLOCKIFY_DESCRIPTION="{_escape_kconfig(str(cfg["clockify_description"]))}"',
        f'CONFIG_MATOS_WEATHER_LOCATION="{_escape_kconfig(str(cfg["weather_location"]))}"',
        f'CONFIG_MATOS_WEATHER_LAT="{_escape_kconfig(str(cfg["weather_lat"]))}"',
        f'CONFIG_MATOS_WEATHER_LON="{_escape_kconfig(str(cfg["weather_lon"]))}"',
        "",
    ]
    SECRETS_DEFAULTS.write_text("\n".join(lines))


def ensure_secrets_defaults_synced() -> bool:
    """Ensure firmware/matos/secrets.defaults matches current device_config.json. Returns True if rewritten."""
    if not SECRETS_DEFAULTS.parent.exists():
        return False
    cfg = load_device_config()
    want_sha = compute_flash_config_sha(cfg)
    want_line = f'CONFIG_MATOS_CONFIG_SHA="{want_sha}"'
    if SECRETS_DEFAULTS.exists():
        try:
            if want_line in SECRETS_DEFAULTS.read_text(errors="ignore"):
                return False
        except OSError:
            pass
    _write_secrets_defaults(cfg)
    return True


def merge_device_config(patch: dict[str, Any]) -> dict[str, Any]:
    """Merge patch onto current Deploy Flash-Defaults in memory WITHOUT overwriting disk files."""
    cfg = load_device_config()
    has_explicit_list = "wifi_networks" in patch and isinstance(patch["wifi_networks"], list)

    for k in DEFAULT_CONFIG:
        if k in patch and patch[k] is not None:
            if k == "wifi_networks":
                cleaned: list[dict[str, str]] = []
                for item in patch[k]:
                    if isinstance(item, dict):
                        s = str(item.get("ssid", "")).strip()
                        p = str(item.get("password", ""))
                        if s:
                            cleaned.append({"ssid": s, "password": p})
                cfg[k] = cleaned[:6]
            elif k in ("companion_port", "companion_audio_port"):
                cfg[k] = int(patch[k])
            elif k in (
                "display_shake_wake",
                "clockify_keep_awake",
                "wispr_enabled",
                "radio_wifi",
                "radio_ble",
                "studio_wifi",
                "studio_ble",
            ):
                cfg[k] = bool(patch[k])
            elif k == "clockify_merge_min":
                cfg[k] = max(0, min(60, int(patch[k])))
            elif k in MATTY_MAX:
                cfg[k] = max(0, min(MATTY_MAX[k], int(patch[k])))
            elif k in ("display_off_bat_s", "auto_off_bat_s", "display_off_usb_s", "auto_off_usb_s"):
                cfg[k] = max(0, min(14400, int(patch[k])))
            elif k == "charge_limit_pct":
                cfg[k] = max(50, min(100, int(patch[k])))
            elif k == "display_brightness_pct":
                cfg[k] = max(10, min(100, int(patch[k])))
            elif k == "enabled_apps":
                cfg[k] = _normalize_enabled_apps(patch[k])
            elif k == "update_channel":
                if str(patch[k]) in ("stable", "beta", "alpha"):
                    cfg[k] = str(patch[k])
            elif k == "release_channel":
                ch = str(patch[k]).strip().lower()
                cfg[k] = ch if ch in VALID_RELEASE_CHANNELS else ""
            else:
                cfg[k] = str(patch[k])

    # Keep primary wifi_ssid / wifi_password synced with wifi_networks[0]
    if has_explicit_list:
        if cfg["wifi_networks"]:
            cfg["wifi_ssid"] = cfg["wifi_networks"][0]["ssid"]
            cfg["wifi_password"] = cfg["wifi_networks"][0]["password"]
        else:
            cfg["wifi_ssid"] = ""
            cfg["wifi_password"] = ""
    elif "wifi_ssid" in patch or "wifi_password" in patch:
        if cfg["wifi_networks"]:
            cfg["wifi_networks"][0] = {
                "ssid": str(cfg["wifi_ssid"]),
                "password": str(cfg["wifi_password"]),
            }
        elif str(cfg["wifi_ssid"]).strip():
            cfg["wifi_networks"] = [{"ssid": str(cfg["wifi_ssid"]), "password": str(cfg["wifi_password"])}]
    return cfg


def save_device_config(patch: dict[str, Any], write_build_defaults: bool = True) -> dict[str, Any]:
    cfg = merge_device_config(patch)
    CONFIG_JSON.write_text(json.dumps(cfg, indent=2))
    if write_build_defaults:
        _write_secrets_defaults(cfg)
    return cfg


def sync_pulled_config_to_store(pulled_cfg: dict[str, Any]) -> bool:
    """Unify synced device config as the single Deploy default store (writes only when changed)."""
    clean = {k: v for k, v in pulled_cfg.items() if k in DEFAULT_CONFIG}
    current = load_device_config()
    merged = merge_device_config(clean)
    if merged == current:
        return False
    prev_sha = compute_flash_config_sha(current)
    next_sha = compute_flash_config_sha(merged)
    CONFIG_JSON.write_text(json.dumps(merged, indent=2))
    if prev_sha != next_sha or not SECRETS_DEFAULTS.exists():
        _write_secrets_defaults(merged)
    return True


def load_flash_config_json() -> dict[str, Any]:
    """Return structured Flash/OTA predefined Config-JSON (Studio host/OTA are auto-configured via Pairing!)."""
    cfg = load_device_config()
    return {
        "wifi": cfg["wifi_networks"],
        "weather": {
            "location": cfg["weather_location"],
            "lat": cfg["weather_lat"],
            "lon": cfg["weather_lon"],
        },
        "clockify": {
            "api_key": cfg["clockify_api_key"],
            "workspace_id": cfg["clockify_workspace_id"],
            "user_id": cfg["clockify_user_id"],
            "project_id": cfg["clockify_project_id"],
            "project_name": cfg["clockify_project_name"],
            "description": cfg["clockify_description"],
        },
    }


def save_flash_config_json(obj: dict[str, Any], write_build_defaults: bool = True) -> dict[str, Any]:
    """Validate and save structured Flash/OTA Config-JSON into device_config.json + secrets.defaults."""
    if not isinstance(obj, dict):
        raise ValueError("Config JSON must be a JSON object")

    patch: dict[str, Any] = {}
    if "wifi" in obj:
        raw_wifi = obj["wifi"]
        if isinstance(raw_wifi, dict):
            raw_wifi = [raw_wifi]
        if not isinstance(raw_wifi, list):
            raise ValueError("'wifi' must be a list of {ssid, password} objects")
        patch["wifi_networks"] = raw_wifi

    if isinstance(obj.get("companion"), dict):
        comp = obj["companion"]
        if "host" in comp:
            patch["companion_host"] = str(comp["host"])
        if "port" in comp:
            patch["companion_port"] = int(comp["port"])
        if "audio_port" in comp:
            patch["companion_audio_port"] = int(comp["audio_port"])
        if "ota_url" in comp:
            patch["ota_url"] = str(comp["ota_url"])
        elif "host" in comp:
            port = int(comp.get("port", 8765) or 8765)
            patch["ota_url"] = f"http://{comp['host']}:{port}/api/ota/matos.bin"

    if isinstance(obj.get("clockify"), dict):
        clk = obj["clockify"]
        for field in ("api_key", "workspace_id", "user_id", "project_id", "project_name", "description"):
            if field in clk and clk[field] is not None:
                patch[f"clockify_{field}"] = str(clk[field])

    if isinstance(obj.get("weather"), dict):
        w = obj["weather"]
        for field in ("location", "lat", "lon"):
            if field in w and w[field] is not None:
                patch[f"weather_{field}"] = str(w[field])

    if "device_ip" in obj and obj["device_ip"] is not None:
        patch["device_ip"] = str(obj["device_ip"])

    save_device_config(patch, write_build_defaults=write_build_defaults)
    return load_flash_config_json()


def load_emulator_env_json() -> dict[str, Any]:
    """Return structured Emulator Environment Config-JSON."""
    dev = load_device_config()
    lan_ip = detect_lan_ip()
    default_env: dict[str, Any] = {
        "wifi": {
            "ssid": "MatOS-Lab",
            "password": "matospassword",
        },
        "companion": {
            "host": lan_ip,
            "port": 8765,
            "audio_port": 8766,
            "ota_url": f"http://{lan_ip}:8765/api/ota/matos.bin",
        },
        "clockify": {
            "api_key": dev["clockify_api_key"],
            "workspace_id": dev["clockify_workspace_id"],
            "user_id": dev["clockify_user_id"],
            "project_id": dev["clockify_project_id"],
            "project_name": dev["clockify_project_name"],
            "description": dev["clockify_description"],
        },
    }
    if EMULATOR_ENV_JSON.exists():
        try:
            saved = json.loads(EMULATOR_ENV_JSON.read_text())
            if isinstance(saved, dict):
                for section in ("wifi", "companion", "clockify"):
                    if isinstance(saved.get(section), dict):
                        default_env[section].update(saved[section])
        except Exception:
            pass
    return default_env


def save_emulator_env_json(obj: dict[str, Any]) -> dict[str, Any]:
    if not isinstance(obj, dict):
        raise ValueError("Environment config JSON must be a JSON object")
    env = load_emulator_env_json()
    for section in ("wifi", "companion", "clockify"):
        if isinstance(obj.get(section), dict):
            env[section].update(obj[section])
    EMULATOR_ENV_JSON.write_text(json.dumps(env, indent=2))
    return env


def build_device_push_payload(
    cfg: dict, pair_token: Optional[str] = None, only: Optional[dict] = None, extra: Optional[dict] = None
) -> dict[str, Any]:
    """Build the unified live configuration payload accepted identically by Wi-Fi, BLE, and USB-C.

    With `only`, just those fields are sent (a tool saved on its own must not overwrite the other tools' live
    values on the stick with possibly stale Studio values)."""
    src = only if only is not None else cfg
    payload: dict[str, Any] = {}
    for k in (
        "wifi_ssid",
        "wifi_password",
        "clockify_api_key",
        "clockify_workspace_id",
        "clockify_user_id",
        "clockify_project_id",
        "clockify_project_name",
        "clockify_description",
        "weather_location",
        "weather_lat",
        "weather_lon",
        "display_shake_wake",
        "clockify_keep_awake",
        "clockify_merge_min",
        "display_off_bat_s",
        "auto_off_bat_s",
        "display_off_usb_s",
        "auto_off_usb_s",
        "charge_limit_pct",
        "display_brightness_pct",
        "radio_wifi",
        "radio_ble",
        "studio_wifi",
        "studio_ble",
        "wispr_enabled",
        "wispr_hotkey",
        "enabled_apps",
        "update_channel",
        *MATTY_MAX,
    ):
        if k in src and src[k] is not None:
            payload[k] = src[k]

    # Always transmit the exact full Wi-Fi priority list so the stick mirrors Studio 1:1 (no hidden old fallback SSIDs!)
    if isinstance(src.get("wifi_networks"), list):
        wifi_list = [
            {"ssid": str(w.get("ssid", "")).strip(), "password": str(w.get("password", ""))}
            for w in src["wifi_networks"]
            if isinstance(w, dict) and str(w.get("ssid", "")).strip()
        ][:6]
        payload["wifi_list"] = json.dumps(wifi_list, separators=(",", ":"))
        payload["wifi_replace"] = True
        payload["wifi_ssid"] = wifi_list[0]["ssid"] if wifi_list else ""
        payload["wifi_password"] = wifi_list[0]["password"] if wifi_list else ""

    payload["config_sha"] = compute_flash_config_sha(cfg)
    if pair_token:
        payload["pair_token"] = pair_token
    if extra:
        payload.update(extra)  # transient commands (never stored in the config)
    return payload


async def send_device_command_http(target_url: str, payload: dict[str, Any]) -> dict:
    """Send a JSON command payload directly to a running MatOS stick (/api/config)."""
    url = target_url.rstrip("/")
    if not url.startswith("http"):
        url = f"http://{url}"
    if not url.endswith("/api/config"):
        url = f"{url}/api/config"
    async with httpx.AsyncClient(timeout=6.0) as client:
        r = await client.post(url, json=payload)
        if r.status_code == 403:
            raise RuntimeError("Stick denied access (invalid or missing pairing token — please pair first).")
        r.raise_for_status()
        return {"ok": True, "url": url, "response": r.json()}


async def push_config_to_device(
    target_url: str, cfg: dict, pair_token: Optional[str] = None, only: Optional[dict] = None, extra: Optional[dict] = None
) -> dict:
    """Push runtime configuration JSON directly into a running MatOS stick's NVS (/api/config)."""
    payload = build_device_push_payload(cfg, pair_token=pair_token, only=only, extra=extra)
    return await send_device_command_http(target_url, payload)


def normalize_pulled_device_config(raw: dict[str, Any]) -> dict[str, Any]:
    """Normalize config JSON read from a stick into Studio's DeviceConfig shape (preserving missing secrets)."""
    base = load_device_config()
    out = dict(base)
    local_pw_by_ssid = {
        str(w.get("ssid", "")): str(w.get("password", ""))
        for w in (base.get("wifi_networks") or [])
        if isinstance(w, dict) and w.get("ssid")
    }

    # Parse wifi_list JSON string from stick if provided
    raw_wl = raw.get("wifi_list")
    if isinstance(raw_wl, str) and raw_wl.strip().startswith("["):
        try:
            parsed = json.loads(raw_wl)
            if isinstance(parsed, list):
                nets: list[dict[str, str]] = []
                for item in parsed:
                    if isinstance(item, dict):
                        s = str(item.get("ssid", "")).strip()
                        p = str(item.get("password", ""))
                        if not p and s in local_pw_by_ssid:
                            p = local_pw_by_ssid[s]
                        if s:
                            nets.append({"ssid": s, "password": p})
                out["wifi_networks"] = nets[:6]
                out["wifi_ssid"] = nets[0]["ssid"] if nets else ""
                out["wifi_password"] = nets[0]["password"] if nets else ""
        except Exception:
            pass
    elif isinstance(raw.get("wifi_ssid"), str):
        s = raw["wifi_ssid"].strip()
        p = str(raw.get("wifi_password") or local_pw_by_ssid.get(s, ""))
        out["wifi_ssid"] = s
        out["wifi_password"] = p
        out["wifi_networks"] = [{"ssid": s, "password": p}] if s else []

    for k in (
        "clockify_workspace_id",
        "clockify_user_id",
        "clockify_project_id",
        "clockify_project_name",
        "clockify_description",
        "weather_location",
        "weather_lat",
        "weather_lon",
        "ota_url",
    ):
        if k in raw and raw[k] is not None:
            out[k] = str(raw[k])

    if isinstance(raw.get("clockify_api_key"), str) and raw["clockify_api_key"]:
        out["clockify_api_key"] = raw["clockify_api_key"]

    for k in (
        "display_shake_wake",
        "clockify_keep_awake",
        "wispr_enabled",
        "radio_wifi",
        "radio_ble",
        "studio_wifi",
        "studio_ble",
    ):
        if isinstance(raw.get(k), bool):
            out[k] = raw[k]
    if isinstance(raw.get("wispr_hotkey"), str) and raw["wispr_hotkey"]:
        out["wispr_hotkey"] = raw["wispr_hotkey"]
    if isinstance(raw.get("clockify_merge_min"), (int, float)):
        out["clockify_merge_min"] = max(0, min(60, int(raw["clockify_merge_min"])))
    for k, hi in MATTY_MAX.items():
        if isinstance(raw.get(k), (int, float)):
            out[k] = max(0, min(hi, int(raw[k])))
    if raw.get("update_channel") in ("stable", "beta", "alpha"):
        out["update_channel"] = raw["update_channel"]
    for k in ("display_off_bat_s", "auto_off_bat_s", "display_off_usb_s", "auto_off_usb_s"):
        if isinstance(raw.get(k), (int, float)):
            out[k] = max(0, min(14400, int(raw[k])))
    if isinstance(raw.get("charge_limit_pct"), (int, float)):
        out["charge_limit_pct"] = max(50, min(100, int(raw["charge_limit_pct"])))
    if isinstance(raw.get("display_brightness_pct"), (int, float)):
        out["display_brightness_pct"] = max(10, min(100, int(raw["display_brightness_pct"])))
    if "enabled_apps" in raw and raw["enabled_apps"] is not None:
        out["enabled_apps"] = _normalize_enabled_apps(raw["enabled_apps"])
    if isinstance(raw.get("version"), str) and raw["version"].strip():
        out["_device_version"] = raw["version"].strip()

    return out


async def pull_config_from_device_http(target_url: str, pair_token: Optional[str] = None) -> dict[str, Any]:
    """Fetch live runtime configuration directly from a running MatOS stick (/api/config)."""
    url = target_url.rstrip("/")
    if not url.startswith("http"):
        url = f"http://{url}"
    if not url.endswith("/api/config"):
        url = f"{url}/api/config"
    headers = {"X-Pair-Token": pair_token} if pair_token else {}
    async with httpx.AsyncClient(timeout=3.5) as client:
        r = await client.get(url, headers=headers)
        r.raise_for_status()
        return normalize_pulled_device_config(r.json())
