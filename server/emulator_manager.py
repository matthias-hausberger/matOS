"""Manages the esp-emu process, virtual M5StickS3 board, control socket, and WebSocket broadcast."""

from __future__ import annotations

import asyncio
import base64
import json
import shutil
import socket
import struct
import threading
import time
from collections import deque
from pathlib import Path
from typing import Any, Optional

import httpx
from fastapi import WebSocket

from firmware_store import ROOT_DIR, inspect_firmware_bin, resolve_firmware_path
from m5sticks3_board import M5StickS3Board, PANEL_H, PANEL_W

ESP_EMU_BIN = ROOT_DIR / ".tools" / "bin" / "esp-emu"
EFUSE_PATH = ROOT_DIR / ".tools" / "m5sticks3_lga56.efuse"


def _ensure_sticks3_efuse() -> Path:
    """Create a 336-byte QEMU-compatible eFuse image identifying ESP32-S3-PICO-1 (LGA56)."""
    if not EFUSE_PATH.exists():
        EFUSE_PATH.parent.mkdir(parents=True, exist_ok=True)
        words = [0] * 84
        # BLK1 starts at word 6: factory MAC 24:0A:C4:53:33:01
        words[6] = 0x53C40A24
        words[7] = 0x00000133
        # BLK1 word 3 (file word 9): WAFER_VERSION_MINOR_LO=2 (rev 0.2), PKG_VERSION=1 (LGA56)
        words[9] |= (2 << 18) | (1 << 21)
        # BLK2 word 4 (file word 16): BLK_VERSION_MAJOR=1 (calib default)
        words[16] |= 1 << 0
        EFUSE_PATH.write_bytes(struct.pack("<84I", *words))
    return EFUSE_PATH


def _find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def _resolve_esp_emu() -> str:
    if ESP_EMU_BIN.exists():
        return str(ESP_EMU_BIN)
    found = shutil.which("esp-emu")
    if found:
        return found
    raise FileNotFoundError(
        "esp-emu binary not found. Run './tools/setup.sh' to install esp-emu v1.5.0."
    )


class EmulatorManager:
    """Singleton orchestrator for running an M5StickS3 firmware inside esp-emu."""

    def __init__(self) -> None:
        self.loop: Optional[asyncio.AbstractEventLoop] = None
        self.clients: set[WebSocket] = set()

        self.proc: Optional[asyncio.subprocess.Process] = None
        self.board: Optional[M5StickS3Board] = None
        self.running = False
        self.powered_on = True
        self.current_firmware: Optional[dict] = None
        self._cfg_future: Optional[asyncio.Future] = None
        self._cfg_lock = asyncio.Lock()
        self.wifi_ssid = "MatOS-Lab"
        self.wifi_password = "matospassword"
        self.wifi_enabled = True
        self.ble_enabled = True
        self.display_offset_mode = "auto"  # "auto" | "sticks3" | "raw"
        self.panel_inverted = True

        self.cosim_port: Optional[int] = None
        self.control_port: Optional[int] = None
        self.started_at: Optional[float] = None

        self.serial_history: deque[dict] = deque(maxlen=400)
        self._frame_task: Optional[asyncio.Task] = None
        self._stdout_task: Optional[asyncio.Task] = None
        self._wait_task: Optional[asyncio.Task] = None
        self._lock = asyncio.Lock()

    def attach_loop(self, loop: asyncio.AbstractEventLoop) -> None:
        self.loop = loop

    async def register_ws(self, ws: WebSocket) -> None:
        await ws.accept()
        self.clients.add(ws)
        # Send initial state snapshot & recent serial logs
        await ws.send_json({"type": "state", "data": self.get_status()})
        if self.serial_history:
            await ws.send_json({"type": "serial_history", "data": list(self.serial_history)})
        # Send current framebuffer if running
        if self.board is not None:
            rgba = self.board.panel.snapshot_rgba(self.display_offset_mode)
            await ws.send_bytes(self._pack_frame(rgba))

    def unregister_ws(self, ws: WebSocket) -> None:
        self.clients.discard(ws)

    def _pack_frame(self, rgba: bytes) -> bytes:
        # Binary message header: 'F' (1 byte), width (u16 LE), height (u16 LE), backlight (u8), payload
        bl = 1 if (self.board and self.board.backlight_on and self.board.power_state.lcd_power) else 0
        return struct.pack("<BHHB", 0x46, PANEL_W, PANEL_H, bl) + rgba

    async def broadcast_json(self, payload: dict[str, Any]) -> None:
        if not self.clients:
            return
        dead: list[WebSocket] = []
        for ws in list(self.clients):
            try:
                await ws.send_json(payload)
            except Exception:
                dead.append(ws)
        for ws in dead:
            self.clients.discard(ws)

    async def broadcast_bytes(self, data: bytes) -> None:
        if not self.clients:
            return
        dead: list[WebSocket] = []
        for ws in list(self.clients):
            try:
                await ws.send_bytes(data)
            except Exception:
                dead.append(ws)
        for ws in dead:
            self.clients.discard(ws)

    def _threadsafe_emit(self, msg: dict[str, Any]) -> None:
        if self.loop and not self.loop.is_closed():
            asyncio.run_coroutine_threadsafe(self.broadcast_json(msg), self.loop)

    def _on_board_event(self, kind: str, data: dict) -> None:
        if kind == "pmic_power_off":
            if self.loop and not self.loop.is_closed():
                self._append_log("system", "M5PM1 SYS_CMD 0xA1 received -> powering off virtual stick")
                asyncio.run_coroutine_threadsafe(self.set_power(False), self.loop)
            return
        self._threadsafe_emit({"type": kind, "data": data})

    def _on_board_audio(self, pcm: bytes, rate: int, channels: int, bits: int) -> None:
        # Forward PCM audio chunks encoded as base64 JSON (or binary packet 0x41)
        if not self.clients or not self.loop or self.loop.is_closed():
            return
        header = struct.pack("<BIHH", 0x41, rate, channels, bits)
        asyncio.run_coroutine_threadsafe(self.broadcast_bytes(header + pcm), self.loop)

    def _append_log(self, stream: str, line: str) -> None:
        entry = {"ts": round(time.time(), 3), "stream": stream, "line": line}
        self.serial_history.append(entry)
        self._threadsafe_emit({"type": "serial", "data": entry})

    def get_status(self) -> dict:
        return {
            "running": self.running,
            "powered_on": self.powered_on,
            "esp_emu_available": ESP_EMU_BIN.exists() or shutil.which("esp-emu") is not None,
            "firmware": self.current_firmware,
            "wifi": {"ssid": self.wifi_ssid, "password": self.wifi_password},
            "connectivity": {
                "wifi_enabled": self.wifi_enabled,
                "ble_enabled": self.ble_enabled,
            },
            "display": {
                "width": PANEL_W,
                "height": PANEL_H,
                "offset_mode": self.display_offset_mode,
                "panel_inverted": self.panel_inverted,
            },
            "started_at": self.started_at,
            "hardware": self.board.status_dict() if self.board else None,
        }

    async def start(
        self,
        filename: str,
        wifi_ssid: Optional[str] = None,
        wifi_password: Optional[str] = None,
    ) -> dict:
        async with self._lock:
            await self._stop_locked()

            esp_emu = _resolve_esp_emu()
            fw_path = resolve_firmware_path(filename)
            fw_info = inspect_firmware_bin(fw_path)

            if wifi_ssid is not None:
                self.wifi_ssid = wifi_ssid
            if wifi_password is not None:
                self.wifi_password = wifi_password

            self.cosim_port = _find_free_port()
            self.control_port = _find_free_port()
            self.serial_history.clear()

            efuse_file = _ensure_sticks3_efuse()

            cmd = [
                esp_emu,
                "--chip",
                "esp32s3",
                "--firmware",
                str(fw_path),
                "--efuse",
                str(efuse_file),
                "--psram-size",
                "8M",
                "--net",
                "user,net=10.0.2.0/24,hostfwd=tcp:127.0.0.1:18080-:80",
                "--wifi-ssid",
                self.wifi_ssid if self.wifi_enabled else "__MATOS_OFFLINE_SIM__",
                "--wifi-password",
                self.wifi_password,
                "--cosim-tcp",
                f"127.0.0.1:{self.cosim_port}",
                "--control-tcp",
                f"127.0.0.1:{self.control_port}",
                "--log-color",
                "never",
            ]
            if fw_info.get("elf_path"):
                cmd.extend(["--elf", fw_info["elf_path"]])

            self._append_log("system", f"Starting esp-emu (ESP32-S3, 8MB PSRAM) with {fw_path.name}...")

            self.proc = await asyncio.create_subprocess_exec(
                *cmd,
                stdin=asyncio.subprocess.PIPE,
                stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.STDOUT,
            )

            asyncio.create_task(self._push_sim_network())

            self.board = M5StickS3Board(
                on_event=self._on_board_event,
                on_audio=self._on_board_audio,
            )
            self.board.panel.panel_inverted = self.panel_inverted
            self.board.start(self.cosim_port)

            self.running = True
            self.powered_on = True
            self.current_firmware = fw_info
            self.started_at = time.time()

            self._stdout_task = asyncio.create_task(self._read_stdout_loop(self.proc))
            self._frame_task = asyncio.create_task(self._frame_broadcast_loop())
            self._wait_task = asyncio.create_task(self._watch_exit(self.proc))

            # Wait briefly for cosim board to attach, then reset chip so boot-time
            # hardware auto-detection (e.g. M5GFX I2C pull-up & PMIC probe) sees
            # every virtual peripheral from instruction 0.
            for _ in range(40):
                if self.board and self.board.attached:
                    await self.send_control("reset")
                    break
                await asyncio.sleep(0.05)

            status = self.get_status()
            await self.broadcast_json({"type": "state", "data": status})
            return status

    async def stop(self) -> dict:
        async with self._lock:
            await self._stop_locked()
            status = self.get_status()
            await self.broadcast_json({"type": "state", "data": status})
            return status

    async def _stop_locked(self) -> None:
        self.running = False
        for task in (self._frame_task, self._stdout_task, self._wait_task):
            if task and not task.done():
                task.cancel()
        self._frame_task = None
        self._stdout_task = None
        self._wait_task = None

        if self.board is not None:
            self.board.stop()
            self.board = None

        if self.proc is not None:
            try:
                if self.proc.returncode is None:
                    self.proc.terminate()
                    try:
                        await asyncio.wait_for(self.proc.wait(), timeout=2.0)
                    except asyncio.TimeoutError:
                        self.proc.kill()
                        await self.proc.wait()
            except ProcessLookupError:
                pass
            self.proc = None

        self.started_at = None

    async def _read_stdout_loop(self, proc: asyncio.subprocess.Process) -> None:
        assert proc.stdout is not None
        try:
            while True:
                raw = await proc.stdout.readline()
                if not raw:
                    break
                line = raw.decode(errors="replace").rstrip("\r\n")
                if line.startswith("@MATOS_CFG_"):
                    fut = self._cfg_future
                    if fut is not None and not fut.done():
                        if line.startswith("@MATOS_CFG_DATA "):
                            fut.set_result(line[len("@MATOS_CFG_DATA "):])
                        elif line.startswith("@MATOS_CFG_OK"):
                            fut.set_result("ok")
                        elif line.startswith("@MATOS_CFG_ERR"):
                            fut.set_exception(RuntimeError("Emulator rejected the config JSON"))
                    continue
                if line.startswith("@MATOS_HTTP_REQ "):
                    payload_str = line[len("@MATOS_HTTP_REQ "):].strip()
                    asyncio.create_task(self._handle_http_bridge_req(proc, payload_str))
                    continue
                self._append_log("uart", line)
        except asyncio.CancelledError:
            pass

    async def _handle_http_bridge_req(self, proc: asyncio.subprocess.Process, payload_str: str) -> None:
        """Generic real-internet HTTPS/HTTP bridge for emulated MatOS over UART0 (zero-sudo)."""
        t0 = time.monotonic()
        req_id = 0
        method = "GET"
        url = ""
        try:
            req = json.loads(payload_str)
            req_id = int(req.get("id", 0))
            method = str(req.get("method", "GET")).upper()
            url = str(req.get("url", ""))
            headers = req.get("headers") or {}
            body = req.get("body")
            async with httpx.AsyncClient(timeout=15.0, follow_redirects=True) as client:
                if not self.wifi_enabled:
                    raise RuntimeError("Simulated Wi-Fi is OFF (offline mode)")
                r = await client.request(
                    method,
                    url,
                    headers={str(k): str(v) for k, v in headers.items()},
                    content=body.encode("utf-8") if isinstance(body, str) and body else None,
                )
            ms = int((time.monotonic() - t0) * 1000)
            # Sanitized log (never print headers / API keys)
            short_url = url.split("?")[0]
            self._append_log("system", f"HTTP Bridge: {method} {short_url} -> HTTP {r.status_code} ({ms} ms)")
            resp_obj = {
                "id": req_id,
                "status": r.status_code,
                "epoch": int(time.time()),
                "body": r.text[:3200],
                "retry_after": int(r.headers.get("retry-after", "0") or 0) if r.status_code == 429 else 0,
            }
            if r.status_code == 429:
                self._append_log("system", f"HTTP 429 headers: {sorted(h.lower() for h in r.headers.keys())}")
        except Exception as e:
            self._append_log("system", f"HTTP Bridge error ({method} {url}): {e}")
            resp_obj = {
                "id": req_id,
                "status": -1,
                "epoch": int(time.time()),
                "body": "",
            }

        if proc.stdin and proc.returncode is None:
            wire = ("@MATOS_HTTP_RES " + json.dumps(resp_obj, separators=(",", ":")) + "\n").encode("utf-8")
            try:
                # Send in 64-byte chunks so ESP32 UART0 RX ring buffer never drops bytes
                for i in range(0, len(wire), 64):
                    proc.stdin.write(wire[i : i + 64])
                    await proc.stdin.drain()
                    if i + 64 < len(wire):
                        await asyncio.sleep(0.004)
            except Exception:
                pass

    async def _watch_exit(self, proc: asyncio.subprocess.Process) -> None:
        try:
            rc = await proc.wait()
            if self.proc is proc:
                self.running = False
                self._append_log("system", f"esp-emu exited with code {rc}")
                await self.broadcast_json({"type": "state", "data": self.get_status()})
        except asyncio.CancelledError:
            pass

    async def _frame_broadcast_loop(self) -> None:
        last_stats_ts = 0.0
        try:
            while self.running and self.board is not None:
                await asyncio.sleep(1 / 30)  # up to 30 FPS
                board = self.board
                if board is None:
                    break
                if board.panel.dirty:
                    rgba = board.panel.snapshot_rgba(self.display_offset_mode)
                    await self.broadcast_bytes(self._pack_frame(rgba))
                now = time.monotonic()
                if now - last_stats_ts >= 0.75:
                    last_stats_ts = now
                    await self.broadcast_json({"type": "hardware", "data": board.status_dict()})
        except asyncio.CancelledError:
            pass

    async def send_uart_input(self, text: str) -> None:
        if self.proc and self.proc.stdin and self.proc.returncode is None:
            data = (text if text.endswith("\n") else text + "\n").encode()
            self.proc.stdin.write(data)
            await self.proc.stdin.drain()
            self._append_log("tx", text.rstrip("\r\n"))

    async def send_control(self, command: str) -> str:
        if not self.running or not self.control_port:
            return "err: emulator not running"
        try:
            reader, writer = await asyncio.wait_for(
                asyncio.open_connection("127.0.0.1", self.control_port), timeout=1.5
            )
            writer.write((command.strip() + "\n").encode())
            await writer.drain()
            reply = await asyncio.wait_for(reader.readline(), timeout=2.0)
            writer.close()
            await writer.wait_closed()
            res = reply.decode(errors="replace").strip()
            self._append_log("system", f"control '{command}' -> {res}")
            return res
        except Exception as e:
            return f"err: {e}"

    async def _uart_write(self, text: str) -> None:
        proc = self.proc
        if not self.running or proc is None or proc.returncode is not None or proc.stdin is None:
            raise RuntimeError("Emulator is not running")
        wire = text.encode("utf-8")
        # 64-byte chunks so the firmware's UART0 RX never drops bytes
        for i in range(0, len(wire), 64):
            proc.stdin.write(wire[i : i + 64])
            await proc.stdin.drain()
            if i + 64 < len(wire):
                await asyncio.sleep(0.004)

    async def _uart_cfg_request(self, line: str, timeout: float = 6.0) -> str:
        """Send one config command over the emulator console (like USB-C) and wait for the answer."""
        async with self._cfg_lock:
            loop = asyncio.get_running_loop()
            self._cfg_future = loop.create_future()
            try:
                await self._uart_write('@MATOS_SIM {"wake":true}\n')
                await asyncio.sleep(0.3)
                await self._uart_write(line + "\n")
                return await asyncio.wait_for(self._cfg_future, timeout)
            except asyncio.TimeoutError:
                raise RuntimeError("Emulator did not answer (is MatOS v0.10.11+ running?)")
            finally:
                self._cfg_future = None

    async def push_config_uart(self, payload: dict) -> None:
        await self._uart_cfg_request("@MATOS_CFG " + json.dumps(payload, separators=(",", ":")))

    async def pull_config_uart(self) -> dict:
        raw = await self._uart_cfg_request("@MATOS_GET_CFG")
        return json.loads(raw)

    async def _push_sim_network(self) -> None:
        """Tell the virtual stick which Wi-Fi its simulated AP offers (retried while the firmware boots)."""
        proc = self.proc
        for delay in (2.0, 3.0, 4.0):
            await asyncio.sleep(delay)
            if proc is not self.proc or not self.running or proc.returncode is not None or not proc.stdin:
                return
            payload = json.dumps(
                {"wifi_ssid": self.wifi_ssid, "wifi_password": self.wifi_password}, separators=(",", ":")
            )
            try:
                proc.stdin.write(f"@MATOS_SIM {payload}\n".encode("utf-8"))
                await proc.stdin.drain()
            except Exception:
                return

    async def set_connectivity(
        self, wifi_enabled: Optional[bool] = None, ble_enabled: Optional[bool] = None
    ) -> dict:
        if wifi_enabled is not None:
            self.wifi_enabled = bool(wifi_enabled)
        if ble_enabled is not None:
            self.ble_enabled = bool(ble_enabled)

        self._append_log(
            "system",
            f"Sim Connectivity: Wi-Fi={'ON' if self.wifi_enabled else 'OFF'}, BLE={'ON' if self.ble_enabled else 'OFF'}",
        )
        if self.running and self.proc and self.proc.stdin and self.proc.returncode is None:
            payload = json.dumps({"wifi": self.wifi_enabled, "ble": self.ble_enabled}, separators=(",", ":"))
            wire = f"@MATOS_SIM {payload}\n".encode("utf-8")
            try:
                self.proc.stdin.write(wire)
                await self.proc.stdin.drain()
            except Exception:
                pass

        st = self.get_status()
        await self.broadcast_json({"type": "state", "data": st})
        return st

    async def set_power(self, on: bool) -> dict:
        if not self.running:
            return self.get_status()
        cmd = "en high" if on else "en low"
        await self.send_control(cmd)
        self.powered_on = bool(on)
        if not on and self.board is not None:
            self.board.panel.reset()
            rgba = self.board.panel.snapshot_rgba(self.display_offset_mode)
            await self.broadcast_bytes(self._pack_frame(rgba))
        status = self.get_status()
        await self.broadcast_json({"type": "state", "data": status})
        return status

    def set_display_options(
        self, offset_mode: Optional[str] = None, panel_inverted: Optional[bool] = None
    ) -> dict:
        if offset_mode in ("auto", "sticks3", "raw"):
            self.display_offset_mode = offset_mode
        if panel_inverted is not None:
            self.panel_inverted = bool(panel_inverted)
            if self.board:
                self.board.panel.panel_inverted = self.panel_inverted
        if self.board:
            self.board.panel.dirty = True
        return self.get_status()
