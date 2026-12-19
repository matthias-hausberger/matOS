"""FastAPI server for MatOS Studio local development (M5StickS3 emulator, firmware hub, local builds, LAN Wi-Fi sticks).

Bluetooth LE and USB-C are handled by the browser (Web Bluetooth / Web Serial); this server only adds what a browser
cannot do: the emulator, local ESP-IDF builds, Wi-Fi LAN discovery/pairing/OTA, and the Wispr Flow hotkey."""

from __future__ import annotations

import asyncio
from contextlib import asynccontextmanager
import os
from pathlib import Path
from typing import Optional

from fastapi import FastAPI, File, HTTPException, Request, UploadFile, WebSocket, WebSocketDisconnect
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse, Response
from pydantic import BaseModel
import httpx
import struct
import time

from audio_bridge import AudioCompanionBridge
from device_registry import DeviceRegistry
from config_store import (
    build_device_push_payload,
    detect_lan_ip,
    load_device_config,
    load_emulator_env_json,
    load_flash_config_json,
    merge_device_config,
    normalize_pulled_device_config,
    pull_config_from_device_http,
    push_config_to_device,
    save_device_config,
    save_emulator_env_json,
    save_flash_config_json,
    send_device_command_http,
    sync_pulled_config_to_store,
)
from emulator_manager import EmulatorManager
from firmware_store import (
    FIRMWARES_DIR,
    download_catalog_firmware,
    download_url_firmware,
    get_catalog_with_status,
    get_unified_firmwares,
    inspect_firmware_bin,
    list_local_firmwares,
    resolve_firmware_path,
)
from matos_builder import (
    MATOS_MERGED_BIN,
    MATOS_OTA_APP_BIN,
    build_matos,
    check_firmware_compatibility,
    download_latest_matos_release,
    fetch_latest_matos_release,
    get_matos_status,
)

manager = EmulatorManager()


def _on_companion_status(st: dict) -> None:
    manager._threadsafe_emit({"type": "companion_status", "data": st})


def _on_companion_pcm(pcm: bytes, rate: int) -> None:
    if not manager.clients or not manager.loop or manager.loop.is_closed():
        return
    # Binary packet 0x4D ('M'): u32 rate LE + int16 mono PCM
    header = struct.pack("<BI", 0x4D, rate)
    asyncio.run_coroutine_threadsafe(manager.broadcast_bytes(header + pcm), manager.loop)


audio_bridge = AudioCompanionBridge(on_status=_on_companion_status, on_pcm=_on_companion_pcm)


def _on_devices_change(devs: list[dict]) -> None:
    manager._threadsafe_emit({"type": "devices_updated", "data": devs})


def _on_pairing_change(st: dict) -> None:
    manager._threadsafe_emit({"type": "pairing_updated", "data": st})


device_registry = DeviceRegistry(
    get_emulator_status=manager.get_status,
    on_change=_on_devices_change,
    on_pairing_change=_on_pairing_change,
)


@asynccontextmanager
async def lifespan(_app: FastAPI):
    manager.attach_loop(asyncio.get_running_loop())
    await audio_bridge.start()
    await device_registry.start()

    async def _bg_check_release() -> None:
        try:
            rel = await fetch_latest_matos_release()
            if rel:
                await manager.broadcast_json({"type": "matos_updated", "data": get_matos_status()})
        except Exception:
            pass

    asyncio.create_task(_bg_check_release())
    yield
    await device_registry.stop()
    await audio_bridge.stop()
    await manager.stop()


app = FastAPI(title="MatOS Studio Server", version="0.1.0", lifespan=lifespan)

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)


class StartRequest(BaseModel):
    filename: str
    wifi_ssid: Optional[str] = None
    wifi_password: Optional[str] = None


class ButtonRequest(BaseModel):
    button: str  # "a" | "b" | "pwr"
    pressed: bool


class ImuRequest(BaseModel):
    pitch: Optional[float] = None
    roll: Optional[float] = None
    yaw: Optional[float] = None
    shake: bool = False
    slide_cm: Optional[float] = None


class PowerRequest(BaseModel):
    battery_mv: Optional[int] = None
    usb_connected: Optional[bool] = None


class IrNecRequest(BaseModel):
    address: int = 0x00
    command: int = 0x45


class DisplayOptionsRequest(BaseModel):
    offset_mode: Optional[str] = None
    panel_inverted: Optional[bool] = None


class SerialInputRequest(BaseModel):
    text: str


class UrlDownloadRequest(BaseModel):
    url: str
    filename: Optional[str] = None


# --- Emulator endpoints ---


@app.get("/api/status")
async def api_status():
    return manager.get_status()


@app.post("/api/emulator/start")
async def api_start(req: StartRequest):
    try:
        # The Simulator config (Emulator Environment) is the single source of truth for the virtual Wi-Fi
        env_wifi = (load_emulator_env_json().get("wifi") or {})
        ssid = req.wifi_ssid or env_wifi.get("ssid") or None
        pw = req.wifi_password if req.wifi_password is not None else env_wifi.get("password")
        return await manager.start(req.filename, ssid, pw)
    except FileNotFoundError as e:
        raise HTTPException(status_code=404, detail=str(e))
    except Exception as e:
        raise HTTPException(status_code=500, detail=str(e))


@app.post("/api/emulator/stop")
async def api_stop():
    return await manager.stop()


class PowerSwitchRequest(BaseModel):
    on: bool


class ConnectivityRequest(BaseModel):
    wifi_enabled: Optional[bool] = None
    ble_enabled: Optional[bool] = None


@app.post("/api/emulator/connectivity")
async def api_connectivity(req: ConnectivityRequest):
    return await manager.set_connectivity(req.wifi_enabled, req.ble_enabled)


@app.post("/api/emulator/reset")
async def api_reset():
    res = await manager.send_control("reset")
    return {"result": res}


@app.post("/api/emulator/power-switch")
async def api_power_switch(req: PowerSwitchRequest):
    return await manager.set_power(req.on)


@app.post("/api/emulator/button")
async def api_button(req: ButtonRequest):
    if not manager.board:
        raise HTTPException(status_code=400, detail="Emulator not running")
    manager.board.set_button(req.button, req.pressed)
    return {"ok": True}


@app.post("/api/emulator/imu")
async def api_imu(req: ImuRequest):
    if not manager.board:
        raise HTTPException(status_code=400, detail="Emulator not running")
    manager.board.update_imu(
        pitch=req.pitch, roll=req.roll, yaw=req.yaw, shake=req.shake, slide_cm=req.slide_cm
    )
    return {"ok": True}


@app.post("/api/emulator/power")
async def api_power(req: PowerRequest):
    if not manager.board:
        raise HTTPException(status_code=400, detail="Emulator not running")
    manager.board.update_power(battery_mv=req.battery_mv, usb_connected=req.usb_connected)
    return {"ok": True}


@app.post("/api/emulator/ir/nec")
async def api_ir_nec(req: IrNecRequest):
    if not manager.board:
        raise HTTPException(status_code=400, detail="Emulator not running")
    manager.board.send_ir_nec(req.address, req.command)
    return {"ok": True}


@app.post("/api/emulator/display")
async def api_display_options(req: DisplayOptionsRequest):
    return manager.set_display_options(req.offset_mode, req.panel_inverted)


@app.post("/api/emulator/serial")
async def api_serial(req: SerialInputRequest):
    await manager.send_uart_input(req.text)
    return {"ok": True}


# --- Firmware Hub endpoints ---


@app.get("/api/firmwares")
async def api_firmwares():
    return {
        "unified": await get_unified_firmwares(),
        "local": list_local_firmwares(),
        "catalog": await get_catalog_with_status(),
    }


@app.post("/api/firmwares/catalog/{catalog_id}/download")
async def api_download_catalog(catalog_id: str):
    def on_progress(p: dict) -> None:
        manager._threadsafe_emit({"type": "download_progress", "data": p})

    try:
        info = await download_catalog_firmware(catalog_id, on_progress=on_progress)
        await manager.broadcast_json({"type": "firmwares_updated", "data": {}})
        return info
    except Exception as e:
        raise HTTPException(status_code=500, detail=str(e))


@app.post("/api/firmwares/download-url")
async def api_download_url(req: UrlDownloadRequest):
    try:
        info = await download_url_firmware(req.url, req.filename)
        await manager.broadcast_json({"type": "firmwares_updated", "data": {}})
        return info
    except Exception as e:
        raise HTTPException(status_code=500, detail=str(e))


@app.post("/api/firmwares/upload")
async def api_upload_firmware(file: UploadFile = File(...)):
    if not file.filename:
        raise HTTPException(status_code=400, detail="Missing filename")
    safe = Path(file.filename).name
    if not (safe.endswith(".bin") or safe.endswith(".elf")):
        raise HTTPException(status_code=400, detail="Only .bin and .elf files are supported")
    dest = FIRMWARES_DIR / safe
    content = await file.read()
    dest.write_bytes(content)
    await manager.broadcast_json({"type": "firmwares_updated", "data": {}})
    if safe.endswith(".bin"):
        return inspect_firmware_bin(dest)
    return {"filename": safe, "size": len(content)}


@app.get("/api/firmwares/file/{filename}")
async def api_firmware_file(filename: str):
    """Raw firmware bytes for the browser's USB-C flasher (local builds and Firmware Hub downloads)."""
    if filename != Path(filename).name or filename.startswith("."):
        raise HTTPException(status_code=400, detail="Invalid firmware filename")
    try:
        p = resolve_firmware_path(filename)
    except FileNotFoundError as e:
        raise HTTPException(status_code=404, detail=str(e))
    return FileResponse(path=str(p), media_type="application/octet-stream", filename=p.name)


@app.delete("/api/firmwares/{filename}")
async def api_delete_firmware(filename: str):
    try:
        p = resolve_firmware_path(filename)
        p.unlink(missing_ok=True)
        p.with_suffix(".meta.json").unlink(missing_ok=True)
        await manager.broadcast_json({"type": "firmwares_updated", "data": {}})
        return {"ok": True}
    except FileNotFoundError as e:
        raise HTTPException(status_code=404, detail=str(e))


# --- MatOS ESP-IDF Build & Local OTA Server ---


class MatosBuildRequest(BaseModel):
    auto_boot: bool = True


@app.get("/api/matos/status")
async def api_matos_status():
    return get_matos_status()


class ReleaseChannelRequest(BaseModel):
    channel: str  # "stable" | "beta" | "alpha"


@app.post("/api/matos/check-release")
async def api_matos_check_release():
    await fetch_latest_matos_release(force=True)
    st = get_matos_status()
    await manager.broadcast_json({"type": "matos_updated", "data": st})
    return st


@app.post("/api/matos/release-channel")
async def api_matos_set_release_channel(req: ReleaseChannelRequest):
    ch = req.channel.strip().lower()
    if ch not in ("local", "stable", "beta", "alpha"):
        raise HTTPException(status_code=400, detail="Channel must be 'local', 'stable', 'beta', or 'alpha'")
    save_device_config({"release_channel": ch}, write_build_defaults=False)
    if ch != "local":
        await fetch_latest_matos_release(force=True, channel=ch)
    st = get_matos_status()
    await manager.broadcast_json({"type": "matos_updated", "data": st})
    return st


@app.post("/api/matos/download-release")
async def api_matos_download_release():
    def on_log(line: str) -> None:
        manager._threadsafe_emit({"type": "flash_log", "data": {"line": line}})
        manager._threadsafe_emit({"type": "build_log", "data": {"line": line}})

    try:
        res = await download_latest_matos_release(on_log=on_log)
        await manager.broadcast_json({"type": "firmwares_updated", "data": {}})
        await manager.broadcast_json({"type": "matos_updated", "data": get_matos_status()})
        return res
    except Exception as e:
        raise HTTPException(status_code=500, detail=str(e))


@app.post("/api/matos/build")
async def api_matos_build(req: MatosBuildRequest):
    def on_log(line: str) -> None:
        manager._threadsafe_emit({"type": "build_log", "data": {"line": line}})

    try:
        res = await build_matos(on_log=on_log)
        await manager.broadcast_json({"type": "firmwares_updated", "data": {}})
        await manager.broadcast_json({"type": "matos_updated", "data": get_matos_status()})
        if res.get("ok") and req.auto_boot and res.get("firmware"):
            await manager.start(res["firmware"]["filename"])
        return res
    except Exception as e:
        raise HTTPException(status_code=500, detail=str(e))


@app.get("/api/ota/manifest.json")
async def api_ota_manifest():
    st = get_matos_status()
    if not st["ota_ready"]:
        raise HTTPException(status_code=404, detail="No MatOS OTA binary built yet")
    return {
        "name": "MatOS",
        "version": "0.1.0",
        "size": st["ota_size"],
        "sha256_prefix": st["ota_sha"],
        "built_at": st["ota_built_at"],
        "urls": st["ota_urls"],
    }


_ota_build_lock = asyncio.Lock()


@app.get("/api/ota/check")
async def api_ota_check(v: str = "", cfg: str = ""):
    """2-Step OTA pre-check: report if a new version, Config-JSON change, or code change is available."""
    st = get_matos_status()
    latest_ver = st.get("source_version") or "0.9.3"
    cur_cfg = st.get("config_sha") or ""
    version_changed = bool(v) and (v.strip() != latest_ver)
    # If the stick reports its active NVS config_sha and it ALREADY matches Studio's current config_sha,
    # do NOT falsely flag config_changed (the stick already received those exact live settings!).
    if cfg.strip():
        config_changed = cfg.strip() != cur_cfg
    else:
        config_changed = bool(st.get("config_dirty"))
    source_changed = bool(st.get("source_dirty"))
    update_available = version_changed or config_changed or source_changed

    if version_changed and config_changed:
        summary = f"v{latest_ver} + Config"
    elif version_changed:
        summary = f"New v{latest_ver}"
    elif config_changed:
        summary = "Config changed"
    elif source_changed:
        summary = f"v{latest_ver} (Rebuild)"
    else:
        summary = f"Up to date v{latest_ver}"

    return {
        "current_version": v or "?",
        "latest_version": latest_ver,
        "version_changed": version_changed,
        "config_changed": config_changed,
        "source_changed": source_changed,
        "update_available": update_available,
        "build_needed": bool(st.get("build_needed")),
        "summary": summary,
    }


def _matos_binaries_stale(st: dict, artifact: Path) -> bool:
    """True if the current channel's MatOS binaries must be (re)built or (re)downloaded before use."""
    if st.get("use_local_build"):
        return bool(st.get("build_needed")) or not artifact.exists()
    return (
        not artifact.exists()
        or bool(st.get("release_update_available"))
        or st.get("firmware_source") != "release"
    )


async def _ensure_matos_binaries(artifact: Path = MATOS_OTA_APP_BIN) -> None:
    """Build (local channel) or download (release channel) the MatOS binaries if needed. Serialized by _ota_build_lock."""
    def on_log(line: str) -> None:
        manager._threadsafe_emit({"type": "build_log", "data": {"line": line}})
        manager._threadsafe_emit({"type": "flash_log", "data": {"line": line}})

    async with _ota_build_lock:
        st = get_matos_status()
        if not _matos_binaries_stale(st, artifact):
            return
        if st.get("use_local_build"):
            manager._append_log(
                "system",
                f"Building local MatOS v{st.get('source_version')} ({st.get('change_reason')})...",
            )
            res = await build_matos(on_log=on_log)
            if not res.get("ok") or not artifact.exists():
                raise HTTPException(status_code=500, detail="Local MatOS build failed")
        else:
            try:
                await download_latest_matos_release(on_log=on_log)
            except Exception as e:
                if not artifact.exists():
                    raise HTTPException(status_code=500, detail=f"No prebuilt MatOS release available: {e}")
        await manager.broadcast_json({"type": "firmwares_updated", "data": {}})
        await manager.broadcast_json({"type": "matos_updated", "data": get_matos_status()})


@app.post("/api/matos/ota-binary")
async def api_matos_ota_binary():
    """Prepare the OTA app binary for the current channel; the browser streams it over BLE or the stick pulls it."""
    await _ensure_matos_binaries(MATOS_OTA_APP_BIN)
    if not MATOS_OTA_APP_BIN.exists():
        raise HTTPException(status_code=404, detail="No MatOS OTA binary available")
    st = get_matos_status()
    return {
        "ok": True,
        "version": st.get("built_version") or st.get("source_version"),
        "size": MATOS_OTA_APP_BIN.stat().st_size,
        "ota_url": device_registry._studio_info()["ota_url"],
        "bin_url": "/api/ota/matos.bin",
    }


@app.post("/api/matos/flash-image")
async def api_matos_flash_image():
    """Prepare the merged full flash image for the current channel; the browser flashes it over USB-C."""
    await _ensure_matos_binaries(MATOS_MERGED_BIN)
    if not MATOS_MERGED_BIN.exists():
        raise HTTPException(status_code=404, detail="No MatOS flash image available")
    st = get_matos_status()
    return {
        "ok": True,
        "version": st.get("built_version") or st.get("source_version"),
        "filename": MATOS_MERGED_BIN.name,
        "url": f"/api/firmwares/file/{MATOS_MERGED_BIN.name}",
    }


_ota_prepare_task: Optional[asyncio.Task] = None


@app.get("/api/ota/prepare")
async def api_ota_prepare():
    """Instant reply for the stick: is the OTA binary ready, or is Studio still building/downloading it?

    Lets the stick tell "Mac unreachable" (no reply) from "Mac is building" (state=building) and only start the
    download once state=ready, so it never waits blindly for a long build.
    """
    global _ota_prepare_task
    st = get_matos_status()
    if _ota_prepare_task is not None and not _ota_prepare_task.done():
        return {"state": "building"}
    if not _matos_binaries_stale(st, MATOS_OTA_APP_BIN):
        return {"state": "ready"}
    if _ota_prepare_task is not None and _ota_prepare_task.done() and _ota_prepare_task.exception() is not None:
        err = str(_ota_prepare_task.exception())
        _ota_prepare_task = None
        return {"state": "failed", "detail": err[:80]}
    _ota_prepare_task = asyncio.create_task(_ensure_matos_binaries(MATOS_OTA_APP_BIN))
    return {"state": "building"}


@app.get("/api/ota/matos.bin")
async def api_ota_binary():
    """Serve the latest MatOS OTA binary based on the active Update Channel (local build vs stable/beta/alpha release)."""
    await _ensure_matos_binaries(MATOS_OTA_APP_BIN)

    if not MATOS_OTA_APP_BIN.exists():
        raise HTTPException(status_code=404, detail="No MatOS OTA binary available yet")

    manager._append_log("system", "OTA server: serving MatOS-m5sticks3-ota.bin to device")
    return FileResponse(
        path=str(MATOS_OTA_APP_BIN),
        media_type="application/octet-stream",
        filename="matos.bin",
    )


# --- LAN Wi-Fi devices, pairing & Companion audio (Bluetooth LE / USB-C live in the browser) ---


@app.get("/api/devices")
async def api_list_devices():
    return {"devices": device_registry.list_devices()}


@app.post("/api/devices/scan")
async def api_scan_devices():
    """Refresh the LAN Wi-Fi device list (sticks announce themselves over UDP beacons)."""
    devs = device_registry.list_devices()
    await manager.broadcast_json({"type": "devices_updated", "data": devs})
    return {"devices": devs}


class PairActionRequest(BaseModel):
    device_id: str
    code: str = ""


class PairRecordRequest(BaseModel):
    device_id: str
    name: Optional[str] = None
    token: str


@app.get("/api/pair/state")
async def api_pair_state():
    return device_registry.get_pairing_state()


@app.post("/api/pair/approve")
async def api_pair_approve(req: PairActionRequest):
    """Approve a pending Wi-Fi pairing request with the 4-digit PIN shown on the stick display."""
    code = req.code.strip()
    if len(code) != 4 or not code.isdigit():
        raise HTTPException(status_code=400, detail="Please enter the 4-digit PIN from the stick display.")
    if req.device_id not in device_registry._pending_pairs:
        raise HTTPException(
            status_code=400,
            detail="No pending Wi-Fi pairing request — open Settings → Studio → Pairing on the stick first.",
        )
    try:
        res = await device_registry.approve_pairing_wifi(req.device_id, code)
    except Exception as e:
        raise HTTPException(status_code=400, detail=str(e))
    await manager.broadcast_json({"type": "devices_updated", "data": device_registry.list_devices()})
    return res


@app.post("/api/pair/record")
async def api_pair_record(req: PairRecordRequest):
    """Remember a pairing the browser completed over Bluetooth LE or USB-C, so Wi-Fi features can use its token."""
    token = req.token.strip()
    if not req.device_id.strip() or not token:
        raise HTTPException(status_code=400, detail="device_id and token are required")
    device_registry.record_paired_device(req.device_id.strip(), name=req.name, token=token)
    await manager.broadcast_json({"type": "devices_updated", "data": device_registry.list_devices()})
    return {"ok": True}


@app.get("/api/pair/tokens")
async def api_pair_tokens():
    """Pairing tokens known to this local server (local development only), keyed by device ID."""
    return {"tokens": device_registry.get_all_tokens()}


@app.post("/api/pair/reject")
async def api_pair_reject(req: PairActionRequest):
    return device_registry.reject_pairing(req.device_id)


@app.post("/api/pair/unpair")
async def api_pair_unpair(req: PairActionRequest):
    return device_registry.unpair_device(req.device_id)


@app.post("/api/devices/forget")
async def api_forget_device(req: PairActionRequest):
    """Completely forget a device (Studio pairing and UDP unpair command)."""
    devs = device_registry.list_devices()
    dev = next((d for d in devs if d["id"] == req.device_id), None)
    device_registry.forget_device(req.device_id, dev.get("name") if dev else None)
    updated_devs = device_registry.list_devices()
    await manager.broadcast_json({"type": "devices_updated", "data": updated_devs})
    return {"ok": True, "forgotten": req.device_id, "devices": updated_devs}


@app.get("/api/companion/status")
async def api_companion_status():
    return audio_bridge.get_status()


@app.get("/api/companion/recording.wav")
async def api_companion_recording():
    wav = audio_bridge.get_recording_wav()
    if not wav:
        raise HTTPException(status_code=404, detail="No Push-to-Talk recording yet")
    return Response(content=wav, media_type="audio/wav")


class WisprConfigRequest(BaseModel):
    enabled: Optional[bool] = None
    hotkey: Optional[str] = None


class WisprKeyRequest(BaseModel):
    pressed: bool


@app.post("/api/companion/wispr")
async def api_companion_wispr(req: WisprConfigRequest):
    return audio_bridge.set_wispr_config(enabled=req.enabled, hotkey=req.hotkey)


@app.post("/api/companion/wispr/key")
async def api_companion_wispr_key(req: WisprKeyRequest):
    """Push-to-Talk press/release from the browser (Bluetooth LE) -> Wispr Flow hotkey on this Mac."""
    return audio_bridge.press_wispr_key(req.pressed)


# --- Device config (local build defaults) ---


@app.get("/api/config/device")
async def api_get_device_config():
    return load_device_config()


@app.post("/api/config/device")
async def api_save_device_config(request: Request):
    """Merge a partial device config into the stored config (and local build defaults unless disabled)."""
    body = await request.json()
    if not isinstance(body, dict):
        raise HTTPException(status_code=400, detail="Config must be a JSON object")
    write_defaults = bool(body.pop("write_build_defaults", True))
    patch = {k: v for k, v in body.items() if v is not None}
    try:
        cfg = save_device_config(patch, write_build_defaults=write_defaults)
    except (TypeError, ValueError) as e:
        raise HTTPException(status_code=400, detail=str(e))
    await manager.broadcast_json({"type": "matos_updated", "data": get_matos_status()})
    return cfg


@app.get("/api/config/flash-json")
async def api_get_flash_config_json():
    return {
        "config": load_flash_config_json(),
        "lan_ip": detect_lan_ip(),
    }


@app.post("/api/config/flash-json")
async def api_save_flash_config_json(request: Request):
    try:
        body = await request.json()
        cfg_obj = body.get("config", body) if isinstance(body, dict) else body
        write_defaults = bool(body.get("write_build_defaults", True)) if isinstance(body, dict) else True
        saved = save_flash_config_json(cfg_obj, write_build_defaults=write_defaults)
        return {"ok": True, "config": saved}
    except Exception as e:
        raise HTTPException(status_code=400, detail=str(e))


@app.get("/api/config/emulator-env")
async def api_get_emulator_env():
    return {"config": load_emulator_env_json()}


@app.post("/api/config/emulator-env")
async def api_save_emulator_env(request: Request):
    try:
        body = await request.json()
        cfg_obj = body.get("config", body) if isinstance(body, dict) else body
        saved = save_emulator_env_json(cfg_obj)
        wifi = saved.get("wifi", {})
        if isinstance(wifi, dict):
            if wifi.get("ssid"):
                manager.wifi_ssid = str(wifi["ssid"])
            if "password" in wifi:
                manager.wifi_password = str(wifi["password"])
        return {"ok": True, "config": saved}
    except Exception as e:
        raise HTTPException(status_code=400, detail=str(e))


class UniversalPushRequest(BaseModel):
    device_id: str
    transport: str = "auto"  # "auto" | "wifi" | "emulator"
    config: Optional[dict] = None
    save_as_flash_default: bool = True
    matty_test: Optional[int] = None  # transient Matty test command (nothing is saved)


def _with_emulator_wifi(cfg: dict) -> dict:
    """Replace Wi-Fi fields with the Simulator config's network (the emulator never sees real credentials)."""
    env = load_emulator_env_json()
    w = env.get("wifi") or {}
    out = dict(cfg)
    ssid = str(w.get("ssid", "MatOS-Lab"))
    pw = str(w.get("password", ""))
    out["wifi_networks"] = [{"ssid": ssid, "password": pw}]
    out["wifi_ssid"] = ssid
    out["wifi_password"] = pw
    return out


def _emulator_env_as_device_config(base: dict) -> dict:
    env = load_emulator_env_json()
    out = _with_emulator_wifi(base)
    c = env.get("clockify") or {}
    for k_env, k_cfg in (
        ("api_key", "clockify_api_key"),
        ("workspace_id", "clockify_workspace_id"),
        ("user_id", "clockify_user_id"),
        ("project_id", "clockify_project_id"),
        ("project_name", "clockify_project_name"),
        ("description", "clockify_description"),
    ):
        if c.get(k_env) is not None:
            out[k_cfg] = c[k_env]
    return out


@app.get("/api/config/pull-universal")
async def api_pull_universal(device_id: str = ""):
    """Fetch live runtime settings from a LAN Wi-Fi stick or the emulator (falls back to the local config store)."""
    devs = device_registry.list_devices()
    dev = next((d for d in devs if d["id"] == device_id), None) if device_id else None
    fallback = load_device_config()
    if not dev:
        return {"ok": True, "source": "local", "config": fallback, "synced_at": time.time()}

    if dev["kind"] == "emulator":
        if dev["online"]:
            try:
                raw = await manager.pull_config_uart()
                cfg = normalize_pulled_device_config(raw)
                cfg.pop("_device_version", None)
                return {"ok": True, "source": "emulator", "config": _with_emulator_wifi(cfg), "synced_at": time.time()}
            except Exception:
                pass
        # Emulator not reachable yet: show the Simulator config (never the real Wi-Fi / Studio defaults)
        return {"ok": True, "source": "emulator-env", "config": _emulator_env_as_device_config(fallback), "synced_at": time.time()}

    pair_token = device_registry.get_pair_token(dev["id"], dev.get("name"))
    if not pair_token:
        return {"ok": True, "source": "local", "config": fallback, "synced_at": time.time()}

    if pair_token and dev.get("ip") and "wifi" in (dev.get("transports") or []):
        try:
            cfg = await pull_config_from_device_http(dev["ip"], pair_token=pair_token)
            dev_ver = cfg.pop("_device_version", None)
            if dev_ver:
                device_registry.record_device_version(dev["id"], dev_ver)
            compat_ok = check_firmware_compatibility(dev_ver or dev.get("version"))["compatible"]
            if compat_ok and sync_pulled_config_to_store(cfg):
                await manager.broadcast_json({"type": "matos_updated", "data": get_matos_status()})
            return {"ok": True, "source": "wifi", "config": cfg, "synced_at": time.time()}
        except Exception:
            pass

    return {"ok": True, "source": "local", "config": fallback, "synced_at": time.time()}


@app.post("/api/devices/{device_id}/probe-version")
async def api_probe_device_version(device_id: str):
    """Probe a LAN Wi-Fi stick's live firmware version without overwriting any settings."""
    devs = device_registry.list_devices()
    dev = next((d for d in devs if d["id"] == device_id), None)
    if not dev:
        raise HTTPException(status_code=404, detail="Device not found")

    detected_ver = ""
    if dev.get("ip") and "wifi" in (dev.get("transports") or []):
        pair_token = device_registry.get_pair_token(dev["id"], dev.get("name"))
        try:
            cfg = await pull_config_from_device_http(dev["ip"], pair_token=pair_token)
            detected_ver = str(cfg.get("_device_version") or "").strip()
        except Exception:
            pass

    if detected_ver:
        device_registry.record_device_version(dev["id"], detected_ver)
        await manager.broadcast_json({"type": "devices_updated", "data": device_registry.list_devices()})
    else:
        detected_ver = str(dev.get("version") or "").strip()
    return check_firmware_compatibility(detected_ver)


@app.post("/api/config/push-universal")
async def api_push_universal(req: UniversalPushRequest):
    """Push live settings to a LAN Wi-Fi stick or the emulator (the browser pushes over Bluetooth LE / USB-C itself)."""
    try:
        _devs = device_registry.list_devices()
        _d = next((d for d in _devs if d["id"] == req.device_id), None)
        is_emu_target = bool(_d and _d["kind"] == "emulator")
        if is_emu_target and req.config:
            # The emulator's Wi-Fi comes from the Simulator config; never merge it into the real Studio config
            req.config = {k: v for k, v in req.config.items() if k not in ("wifi_ssid", "wifi_password", "wifi_networks")}
        extra = {"matty_test": req.matty_test} if req.matty_test is not None else None
        only_cfg = req.config or ({} if extra else None)
        if req.config:
            if not is_emu_target:
                # Unified single config store: real device settings always sync to Deploy defaults on disk!
                cfg = save_device_config(req.config, write_build_defaults=True)
                await manager.broadcast_json({"type": "matos_updated", "data": get_matos_status()})
            else:
                # Emulator push stays isolated from real hardware Deploy defaults
                cfg = merge_device_config(req.config)
        else:
            cfg = load_device_config()

        devs = device_registry.list_devices()
        dev = next((d for d in devs if d["id"] == req.device_id), None)
        if not dev:
            raise ValueError(f"Device '{req.device_id}' not found")

        if dev["kind"] == "emulator":
            if not dev["online"]:
                raise RuntimeError("Emulator is stopped — please start it in Develop first")
            await manager.push_config_uart(build_device_push_payload(_with_emulator_wifi(cfg), only=only_cfg, extra=extra))
            return {"ok": True, "transport": "emulator", "target": "console", "detail": {"ok": True}}

        pair_token = device_registry.get_pair_token(dev["id"], dev.get("name"))
        if not pair_token:
            raise PermissionError("Device is not paired yet — please pair with the 4-digit PIN first!")

        if req.transport not in ("auto", "wifi"):
            raise ValueError(f"Unsupported transport for the local server: {req.transport}")
        if not (dev.get("ip") and "wifi" in (dev.get("transports") or [])):
            raise RuntimeError(f"{dev['name']} is not reachable over Wi-Fi")
        res = await push_config_to_device(dev["ip"], cfg, pair_token=pair_token, only=only_cfg, extra=extra)
        return {"ok": True, "transport": "wifi", "target": dev["ip"], "detail": res}
    except Exception as e:
        raise HTTPException(status_code=400, detail=str(e))


@app.post("/api/devices/{device_id}/ota")
async def api_trigger_device_ota(device_id: str):
    """Prepare MatOS for the current channel, then tell a paired LAN Wi-Fi stick to pull it from this server."""
    devs = device_registry.list_devices()
    dev = next((d for d in devs if d["id"] == device_id), None)
    if not dev:
        raise HTTPException(status_code=404, detail=f"Device '{device_id}' not found")
    if dev["kind"] == "emulator":
        raise HTTPException(status_code=400, detail="The emulator runs local builds directly — OTA is for physical sticks.")
    if not (dev.get("ip") and "wifi" in (dev.get("transports") or [])):
        raise HTTPException(status_code=400, detail=f"{dev['name']} is not reachable over Wi-Fi.")
    pair_token = device_registry.get_pair_token(dev["id"], dev.get("name"))
    if not pair_token:
        raise HTTPException(status_code=403, detail="Device must be paired to trigger an OTA update.")

    await _ensure_matos_binaries(MATOS_OTA_APP_BIN)
    if not MATOS_OTA_APP_BIN.exists():
        raise HTTPException(status_code=404, detail="No MatOS OTA binary ready — download the latest release first.")

    st_after = get_matos_status()
    studio = device_registry._studio_info()
    ota_payload: dict[str, object] = {
        "cmd": "ota",
        "ota_url": studio["ota_url"],
        "companion_host": studio["host"],
        "companion_port": studio["port"],
        "pair_token": pair_token,
    }
    try:
        await send_device_command_http(dev["ip"], ota_payload)
    except Exception as e:
        raise HTTPException(status_code=400, detail=str(e))
    manager._append_log(
        "system",
        f"OTA update v{st_after.get('built_version')} triggered on {dev['name']} via Wi-Fi ({studio['ota_url']})",
    )
    return {
        "ok": True,
        "transport": "wifi",
        "version": st_after.get("built_version") or st_after.get("source_version"),
        "ota_url": studio["ota_url"],
    }


@app.api_route("/api/clockify/proxy/{path:path}", methods=["GET", "POST", "PATCH", "PUT", "DELETE"])
async def api_clockify_proxy(path: str, request: Request):
    """Fast local HTTPS proxy for emulated MatOS (bypasses Tailscale DNS & slow emulated TLS)."""
    qs = f"?{request.url.query}" if request.url.query else ""
    target = f"https://api.clockify.me/api/v1/{path}{qs}"
    headers = {"Accept": "application/json"}
    if "x-api-key" in request.headers:
        headers["X-Api-Key"] = request.headers["x-api-key"]
    if "content-type" in request.headers:
        headers["Content-Type"] = request.headers["content-type"]
    body = await request.body()
    async with httpx.AsyncClient(timeout=15.0) as client:
        r = await client.request(
            request.method,
            target,
            headers=headers,
            content=body if body else None,
        )
    return Response(
        content=r.content,
        status_code=r.status_code,
        media_type=r.headers.get("content-type", "application/json"),
        headers={"X-Server-Epoch": str(int(time.time()))},
    )


# --- WebSocket for real-time Display, Serial, Hardware & Input ---


@app.websocket("/ws")
async def ws_endpoint(ws: WebSocket):
    await manager.register_ws(ws)
    try:
        while True:
            msg = await ws.receive_json()
            kind = msg.get("type")
            if kind == "button" and manager.board:
                manager.board.set_button(msg.get("button", "a"), bool(msg.get("pressed", False)))
            elif kind == "imu" and manager.board:
                manager.board.update_imu(
                    pitch=msg.get("pitch"),
                    roll=msg.get("roll"),
                    yaw=msg.get("yaw"),
                    shake=bool(msg.get("shake", False)),
                    slide_cm=msg.get("slide_cm"),
                    temp_c=msg.get("temp_c"),
                )
            elif kind == "power" and manager.board:
                manager.board.update_power(
                    battery_mv=msg.get("battery_mv"),
                    usb_connected=msg.get("usb_connected"),
                )
            elif kind == "ir_nec" and manager.board:
                manager.board.send_ir_nec(int(msg.get("address", 0)), int(msg.get("command", 0x45)))
            elif kind == "serial":
                await manager.send_uart_input(str(msg.get("text", "")))
            elif kind == "reset":
                await manager.send_control("reset")
            elif kind == "power_switch":
                await manager.set_power(bool(msg.get("on", True)))
            elif kind == "connectivity":
                await manager.set_connectivity(
                    wifi_enabled=msg.get("wifi_enabled"),
                    ble_enabled=msg.get("ble_enabled"),
                )
    except WebSocketDisconnect:
        pass
    finally:
        manager.unregister_ws(ws)


if __name__ == "__main__":
    import uvicorn

    host = os.environ.get("MATOS_HOST", "0.0.0.0")
    port = int(os.environ.get("MATOS_API_PORT", "8765"))
    uvicorn.run(app, host=host, port=port, reload=False)
