"""ESP-IDF MatOS build runner and local OTA update server helper."""

from __future__ import annotations

import asyncio
import hashlib
import json
import os
import re
import shutil
import sys
import time
from pathlib import Path
from typing import Any, Callable, Optional

import httpx

from config_store import (
    VALID_RELEASE_CHANNELS,
    compute_flash_config_sha,
    detect_lan_ip,
    ensure_secrets_defaults_synced,
    load_device_config,
)
from firmware_store import FIRMWARES_DIR, ROOT_DIR, inspect_firmware_bin

MATOS_DIR = ROOT_DIR / "firmware" / "matos"
MATOS_BUILD_DIR = MATOS_DIR / "build"
MATOS_MERGED_BIN = FIRMWARES_DIR / "MatOS-m5sticks3.bin"
MATOS_ELF = FIRMWARES_DIR / "MatOS-m5sticks3.elf"
MATOS_OTA_APP_BIN = FIRMWARES_DIR / "MatOS-m5sticks3-ota.bin"
MATOS_RELEASE_REPO = os.environ.get("MATOS_RELEASE_REPO", "matthias-hausberger/matOS")

# Companion version & supported stick firmware range: shared with the web Companion (single source of truth)
COMPAT_JSON = ROOT_DIR / "studio" / "src" / "companion" / "compat.json"


def load_compat() -> dict[str, str]:
    raw = json.loads(COMPAT_JSON.read_text())
    return {
        "companion_version": str(raw["companion_version"]),
        "min_compat_fw_version": str(raw["min_fw"]),
        "max_compat_fw_version": str(raw.get("max_fw") or ""),
    }


def check_firmware_compatibility(fw_version: Optional[str]) -> dict[str, Any]:
    """Compare a stick's firmware version against this Companion's supported compatibility window."""
    compat = load_compat()
    ver = _norm_ver(fw_version)
    if not ver:
        return {"compatible": False, "status": "no_firmware", "device_version": "", **compat}
    v_key = _semver_key(ver)
    min_key = _semver_key(compat["min_compat_fw_version"])
    max_key = _semver_key(compat["max_compat_fw_version"]) if compat["max_compat_fw_version"] else None
    if v_key < min_key:
        status = "too_old"
        compatible = False
    elif max_key and v_key > max_key:
        status = "too_new"
        compatible = False
    else:
        status = "compatible"
        compatible = True
    return {"compatible": compatible, "status": status, "device_version": ver, **compat}

_RELEASE_CACHE: dict[str, Optional[dict[str, Any]]] = {}
_RELEASE_CACHE_TS: dict[str, float] = {}
_RELEASE_CACHE_TTL_S: float = 600.0


def get_release_channel() -> str:
    raw = str(load_device_config().get("release_channel") or "").strip().lower()
    # During local development (Studio + ESP-IDF), default to "local" unless explicitly switched to a remote channel
    if raw in VALID_RELEASE_CHANNELS:
        return raw
    return "local" if find_esp_idf() is not None else "stable"


def _norm_ver(v: Optional[str]) -> str:
    return (v or "").strip().lstrip("vV")


def _classify_release_channel(tag: str, prerelease: bool) -> str:
    low = tag.lower()
    if any(tok in low for tok in ("-alpha", ".alpha", "-nightly", "-dev", "-canary")):
        return "alpha"
    if any(tok in low for tok in ("-beta", ".beta", "-rc", ".rc")) or prerelease:
        return "beta"
    return "stable"


def _channel_allows(selected: str, rel_channel: str) -> bool:
    if selected == "alpha":
        return rel_channel in ("stable", "beta", "alpha")
    if selected == "beta":
        return rel_channel in ("stable", "beta")
    return rel_channel == "stable"


def _semver_key(v: Optional[str]) -> tuple[int, int, int, int, int]:
    """Compare SemVer including pre-releases: 0.10.25-alpha1 < 0.10.25-beta1 < 0.10.25."""
    s = _norm_ver(v)
    if not s:
        return (0, 0, 0, 0, 0)
    parts = s.split("-", 1)
    nums = [int(x) for x in re.findall(r"\d+", parts[0])]
    while len(nums) < 3:
        nums.append(0)
    if len(parts) == 1:
        return (nums[0], nums[1], nums[2], 4, 0)
    pre = parts[1].lower()
    if "nightly" in pre or "dev" in pre:
        rank = 0
    elif "alpha" in pre:
        rank = 1
    elif "beta" in pre:
        rank = 2
    elif "rc" in pre:
        rank = 3
    else:
        rank = 1
    pre_nums = [int(x) for x in re.findall(r"\d+", pre)]
    pre_num = pre_nums[0] if pre_nums else 0
    return (nums[0], nums[1], nums[2], rank, pre_num)


async def fetch_latest_matos_release(force: bool = False, channel: Optional[str] = None) -> Optional[dict[str, Any]]:
    """Query GitHub Releases for the latest prebuilt MatOS firmware matching the selected channel (local/stable/beta/alpha)."""
    ch = (channel or get_release_channel()).strip().lower()
    if ch == "local":
        return None
    if ch not in ("stable", "beta", "alpha"):
        ch = "stable"
    now = time.monotonic()
    if not force and ch in _RELEASE_CACHE_TS and (now - _RELEASE_CACHE_TS[ch]) < _RELEASE_CACHE_TTL_S:
        return _RELEASE_CACHE.get(ch)

    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "MatOS-Studio/1.0",
    }
    try:
        async with httpx.AsyncClient(follow_redirects=True, timeout=10.0) as client:
            r = await client.get(
                f"https://api.github.com/repos/{MATOS_RELEASE_REPO}/releases",
                params={"per_page": 25},
                headers=headers,
            )
            if r.status_code != 200:
                _RELEASE_CACHE_TS[ch] = now
                return _RELEASE_CACHE.get(ch)
            releases = r.json()
            if not isinstance(releases, list):
                _RELEASE_CACHE_TS[ch] = now
                return _RELEASE_CACHE.get(ch)

            candidates: list[dict[str, Any]] = []
            for rel in releases:
                if not isinstance(rel, dict) or rel.get("draft"):
                    continue
                assets = rel.get("assets") or []
                merged_asset = next((a for a in assets if a.get("name") == "MatOS-m5sticks3.bin"), None)
                ota_asset = next((a for a in assets if a.get("name") == "MatOS-m5sticks3-ota.bin"), None)
                if not merged_asset and not ota_asset:
                    continue
                tag = str(rel.get("tag_name") or "").strip()
                rel_ch = _classify_release_channel(tag, bool(rel.get("prerelease")))
                if not _channel_allows(ch, rel_ch):
                    continue
                candidates.append({
                    "repo": MATOS_RELEASE_REPO,
                    "tag": tag,
                    "version": _norm_ver(tag),
                    "channel": rel_ch,
                    "prerelease": rel_ch != "stable",
                    "html_url": rel.get("html_url"),
                    "published_at": rel.get("published_at"),
                    "merged_url": merged_asset.get("browser_download_url") if merged_asset else None,
                    "merged_size": merged_asset.get("size", 0) if merged_asset else 0,
                    "ota_url": ota_asset.get("browser_download_url") if ota_asset else None,
                    "ota_size": ota_asset.get("size", 0) if ota_asset else 0,
                })

            best = max(candidates, key=lambda c: _semver_key(c["version"])) if candidates else None
            _RELEASE_CACHE[ch] = best
            _RELEASE_CACHE_TS[ch] = now
            return best
    except Exception:
        _RELEASE_CACHE_TS[ch] = now
        return _RELEASE_CACHE.get(ch)


async def download_latest_matos_release(on_log: Optional[Callable[[str], None]] = None) -> dict[str, Any]:
    """Download the latest prebuilt MatOS merged + OTA binaries from GitHub Releases (no ESP-IDF needed!)."""
    def emit(line: str) -> None:
        if on_log:
            on_log(line)

    rel = await fetch_latest_matos_release(force=True)
    if not rel or not rel.get("merged_url"):
        raise RuntimeError(
            f"No prebuilt MatOS release found on GitHub ({MATOS_RELEASE_REPO}). "
            "Push a git tag like v0.10.24 to publish prebuilt firmware."
        )

    ver = rel["version"] or rel["tag"]
    emit(f"==> Downloading prebuilt MatOS v{ver} from {MATOS_RELEASE_REPO}...")

    async def _dl(url: str, dest: Path, label: str) -> None:
        tmp = dest.with_suffix(dest.suffix + ".part")
        async with httpx.AsyncClient(follow_redirects=True, timeout=120.0) as client:
            async with client.stream("GET", url, headers={"User-Agent": "MatOS-Studio/1.0"}) as resp:
                resp.raise_for_status()
                total = int(resp.headers.get("content-length") or 0)
                got = 0
                with tmp.open("wb") as f:
                    async for chunk in resp.aiter_bytes(65536):
                        f.write(chunk)
                        got += len(chunk)
        tmp.replace(dest)
        emit(f"==> Downloaded {label} ({got / (1024 * 1024):.2f} MB)")

    await _dl(rel["merged_url"], MATOS_MERGED_BIN, MATOS_MERGED_BIN.name)
    if rel.get("ota_url"):
        await _dl(rel["ota_url"], MATOS_OTA_APP_BIN, MATOS_OTA_APP_BIN.name)

    meta = {
        "name": "MatOS (Prebuilt Release)",
        "version": ver,
        "source": "release",
        "release_tag": rel["tag"],
        "source_url": rel.get("html_url"),
        "default_rotation": 0,
        "downloaded_at": time.time(),
    }
    MATOS_MERGED_BIN.with_suffix(".meta.json").write_text(json.dumps(meta, indent=2))
    emit(f"==> Prebuilt MatOS v{ver} ready for USB-C flashing & OTA")

    return {
        "ok": True,
        "version": ver,
        "firmware": inspect_firmware_bin(MATOS_MERGED_BIN),
        "status": get_matos_status(),
    }


def find_esp_idf() -> Optional[Path]:
    candidates = [
        Path(os.environ["IDF_PATH"]) if os.environ.get("IDF_PATH") else None,
        Path.home() / "esp" / "esp-idf",
        Path.home() / "esp-idf",
        Path("/opt/esp-idf"),
    ]
    for c in candidates:
        if c and (c / "export.sh").exists():
            return c
    return None


def get_local_lan_ip() -> str:
    return detect_lan_ip()


def get_source_matos_version() -> str:
    main_c = MATOS_DIR / "main" / "main.c"
    if main_c.exists():
        m = re.search(r'#define\s+MATOS_VERSION\s+"([^"]+)"', main_c.read_text(errors="ignore"))
        if m:
            return m.group(1)
    return "0.9.2"


def _latest_source_mtime() -> float:
    latest = 0.0
    main_dir = MATOS_DIR / "main"
    if main_dir.exists():
        for p in main_dir.iterdir():
            if p.is_file() and (p.suffix in (".c", ".h") or p.name in ("CMakeLists.txt", "Kconfig.projbuild")):
                latest = max(latest, p.stat().st_mtime)
    for extra in (MATOS_DIR / "sdkconfig.defaults", MATOS_DIR / "partitions.csv"):
        if extra.exists():
            latest = max(latest, extra.stat().st_mtime)
    return latest


def get_matos_status() -> dict:
    idf = find_esp_idf()
    ota_exists = MATOS_OTA_APP_BIN.exists()
    ota_sha = None
    ota_size = 0
    ota_mtime = None
    if ota_exists:
        data = MATOS_OTA_APP_BIN.read_bytes()
        ota_size = len(data)
        ota_sha = hashlib.sha256(data).hexdigest()[:12]
        ota_mtime = MATOS_OTA_APP_BIN.stat().st_mtime

    api_port = int(os.environ.get("MATOS_API_PORT", "8765"))
    lan_ip = get_local_lan_ip()

    meta_path = MATOS_MERGED_BIN.with_suffix(".meta.json")
    built_version = None
    built_config_sha = None
    firmware_source = None
    if meta_path.exists():
        try:
            mdata = json.loads(meta_path.read_text())
            built_version = mdata.get("version")
            built_config_sha = mdata.get("config_sha")
            firmware_source = mdata.get("source") or "local_build"
        except Exception:
            pass

    merged_exists = MATOS_MERGED_BIN.exists()
    merged_mtime = MATOS_MERGED_BIN.stat().st_mtime if merged_exists else 0.0

    ch = get_release_channel()
    rel = None if ch == "local" else _RELEASE_CACHE.get(ch)
    latest_release_version = rel.get("version") if rel else None
    latest_release_channel = rel.get("channel") if rel else None
    latest_release_url = rel.get("html_url") if rel else None
    release_update_available = bool(
        ch != "local"
        and latest_release_version
        and (
            not merged_exists
            or not built_version
            or _semver_key(latest_release_version) > _semver_key(built_version)
        )
    )

    current_config_sha = compute_flash_config_sha()
    use_local_build = (ch == "local") and (idf is not None)

    if not use_local_build:
        # Remote release channel (stable / beta / alpha): never force a local ESP-IDF rebuild; use prebuilt GitHub Releases for the selected channel!
        effective_version = latest_release_version or built_version or ""
        source_dirty = False
        config_dirty = False
        build_needed = False
        if release_update_available:
            change_reason = f"{ch.capitalize()} Release v{latest_release_version} available"
        elif merged_exists:
            src_lbl = "Prebuilt" if firmware_source == "release" else "Local"
            change_reason = f"{src_lbl} v{built_version or effective_version}"
        else:
            change_reason = f"No {ch.capitalize()} release downloaded"
    else:
        effective_version = get_source_matos_version()
        ensure_secrets_defaults_synced()
        secrets_file = MATOS_DIR / "secrets.defaults"
        config_dirty = False
        if not merged_exists:
            config_dirty = True
        elif built_config_sha and built_config_sha != current_config_sha:
            config_dirty = True
        elif secrets_file.exists() and secrets_file.stat().st_mtime > merged_mtime + 1.0:
            config_dirty = True

        source_dirty = (not merged_exists) or (_latest_source_mtime() > merged_mtime + 1.0) or (
            built_version is not None and built_version != effective_version
        )
        build_needed = (not merged_exists) or (not ota_exists) or source_dirty or config_dirty

        if not merged_exists:
            change_reason = "No build yet"
        elif source_dirty and config_dirty:
            change_reason = "Code & config JSON changed"
        elif config_dirty:
            change_reason = "Config JSON changed"
        elif source_dirty:
            change_reason = f"New version v{effective_version} / code changed"
        else:
            change_reason = "Up to date"

    return {
        **load_compat(),
        "idf_installed": idf is not None,
        "idf_path": str(idf) if idf else None,
        "project_dir": str(MATOS_DIR),
        "firmware_source": firmware_source,
        "release_repo": MATOS_RELEASE_REPO,
        "release_channel": ch,
        "use_local_build": use_local_build,
        "latest_release_version": latest_release_version,
        "latest_release_channel": latest_release_channel,
        "latest_release_url": latest_release_url,
        "release_update_available": release_update_available,
        "merged_bin_ready": merged_exists,
        "merged_filename": MATOS_MERGED_BIN.name if merged_exists else None,
        "source_version": effective_version,
        "built_version": built_version or effective_version,
        "config_sha": current_config_sha,
        "built_config_sha": built_config_sha,
        "source_dirty": source_dirty,
        "config_dirty": config_dirty,
        "build_needed": build_needed,
        "change_reason": change_reason,
        "ota_ready": ota_exists,
        "ota_size": ota_size,
        "ota_sha": ota_sha,
        "ota_built_at": ota_mtime,
        "ota_urls": {
            "emulator": f"http://{lan_ip}:{api_port}/api/ota/matos.bin",
            "lan": f"http://{lan_ip}:{api_port}/api/ota/matos.bin",
        },
    }


async def build_matos(on_log: Optional[Callable[[str], None]] = None) -> dict:
    """Build MatOS with ESP-IDF, merge flash image for esp-emu/USB, and publish OTA app binary."""
    idf = find_esp_idf()
    if idf is None:
        raise RuntimeError("ESP-IDF not found (expected in ~/esp/esp-idf)")

    def emit(line: str) -> None:
        if on_log:
            on_log(line)

    emit(f"==> Using ESP-IDF at {idf}")
    # Auto-detect installed ESP-IDF python_env so conda/homebrew PATH differences never break export.sh
    py_envs = sorted((Path.home() / ".espressif" / "python_env").glob("idf*_env"))
    env_prefix = ""
    if py_envs:
        py_env = py_envs[-1]
        env_prefix = f'export IDF_PYTHON_ENV_PATH="{py_env}"; export PATH="{py_env}/bin:$PATH"; '

    ensure_secrets_defaults_synced()
    secrets_file = MATOS_DIR / "secrets.defaults"
    defaults_arg = (
        '-DSDKCONFIG_DEFAULTS="sdkconfig.defaults;secrets.defaults"'
        if secrets_file.exists()
        else '-DSDKCONFIG_DEFAULTS="sdkconfig.defaults"'
    )
    # If secrets.defaults is newer than sdkconfig, remove sdkconfig so new defaults apply cleanly
    sdkconfig_path = MATOS_DIR / "sdkconfig"
    if secrets_file.exists() and sdkconfig_path.exists():
        if secrets_file.stat().st_mtime > sdkconfig_path.stat().st_mtime:
            sdkconfig_path.unlink(missing_ok=True)

    target_step = f'idf.py {defaults_arg} set-target esp32s3 && ' if not sdkconfig_path.exists() else ""
    build_cmd = (
        f'unset VIRTUAL_ENV PYTHONHOME PYTHONPATH; '
        f'{env_prefix}'
        f'source "{idf}/export.sh" && '
        f'cd "{MATOS_DIR}" && '
        f'{target_step}'
        f'idf.py {defaults_arg} build'
    )
    proc = await asyncio.create_subprocess_exec(
        "/bin/zsh",
        "-lc",
        build_cmd,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.STDOUT,
    )
    lines: list[str] = []
    assert proc.stdout is not None
    while True:
        raw = await proc.stdout.readline()
        if not raw:
            break
        line = raw.decode(errors="replace").rstrip("\r\n")
        lines.append(line)
        emit(line)

    rc = await proc.wait()
    if rc != 0:
        return {"ok": False, "exit_code": rc, "output": lines[-60:]}

    # Merge flash binary using esptool (bootloader + partition table + ota_data + app)
    flasher_args_path = MATOS_BUILD_DIR / "flasher_args.json"
    if not flasher_args_path.exists():
        return {"ok": False, "exit_code": 1, "output": ["flasher_args.json missing"]}

    fargs = json.loads(flasher_args_path.read_text())
    flash_files = fargs.get("flash_files", {})
    merge_cmd = [
        sys.executable,
        "-m",
        "esptool",
        "--chip",
        "esp32s3",
        "merge-bin",
        "-o",
        str(MATOS_MERGED_BIN),
        "--flash-mode",
        fargs.get("flash_settings", {}).get("flash_mode", "dio"),
        "--flash-size",
        fargs.get("flash_settings", {}).get("flash_size", "8MB"),
    ]
    for offset, rel_path in sorted(flash_files.items(), key=lambda kv: int(kv[0], 16)):
        merge_cmd.extend([offset, str(MATOS_BUILD_DIR / rel_path)])

    emit("==> Merging flash image for M5StickS3 (8MB)...")
    mproc = await asyncio.create_subprocess_exec(
        *merge_cmd,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.STDOUT,
    )
    assert mproc.stdout is not None
    while True:
        raw = await mproc.stdout.readline()
        if not raw:
            break
        line = raw.decode(errors="replace").rstrip("\r\n")
        lines.append(line)
        emit(line)
    mrc = await mproc.wait()
    if mrc != 0:
        return {"ok": False, "exit_code": mrc, "output": lines[-40:]}

    # Copy ELF (enables BLE interception in esp-emu) and app-only binary for OTA!
    app_bin = MATOS_BUILD_DIR / "matos.bin"
    app_elf = MATOS_BUILD_DIR / "matos.elf"
    if app_bin.exists():
        shutil.copy2(app_bin, MATOS_OTA_APP_BIN)
    if app_elf.exists():
        shutil.copy2(app_elf, MATOS_ELF)

    src_ver = get_source_matos_version()
    cfg_sha = compute_flash_config_sha()
    meta = {
        "name": "MatOS (Local Build)",
        "version": src_ver,
        "config_sha": cfg_sha,
        "default_rotation": 0,
        "built_at": time.time(),
    }
    MATOS_MERGED_BIN.with_suffix(".meta.json").write_text(json.dumps(meta, indent=2))
    emit(f"==> Build ready! v{src_ver} (cfg #{cfg_sha}) | Merged: {MATOS_MERGED_BIN.name} | OTA: {MATOS_OTA_APP_BIN.name}")

    return {
        "ok": True,
        "exit_code": 0,
        "firmware": inspect_firmware_bin(MATOS_MERGED_BIN),
        "status": get_matos_status(),
    }
