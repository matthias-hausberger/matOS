"""LAN device discovery & Studio Pairing registry for local development (Wi-Fi UDP :8767 + Emulator).

Bluetooth LE and USB-C sticks are handled by the browser (Web Bluetooth / Web Serial), not by this server."""

from __future__ import annotations

import asyncio
import hashlib
import hmac
import json
import os
import secrets
import socket
import time
from typing import Any, Callable, Optional

from config_store import detect_lan_ip
from firmware_store import DATA_DIR, ROOT_DIR

DISCOVERY_UDP_PORT = 8767
WIFI_OFFLINE_AFTER_S = 12.0
PAIR_REQUEST_TTL_S = 90.0
PAIRED_DEVICES_JSON = (
    (DATA_DIR / "paired_devices.json")
    if os.environ.get("MATOS_DATA_DIR")
    else (ROOT_DIR / "server" / "paired_devices.json")
)



def _token_fingerprint(token: str) -> str:
    """What a paired stick broadcasts instead of its token: the first 16 hex chars of SHA-256(token)."""
    return hashlib.sha256(token.encode()).hexdigest()[:16]

class _DiscoveryUdpProtocol(asyncio.DatagramProtocol):
    def __init__(self, registry: "DeviceRegistry") -> None:
        self.registry = registry

    def datagram_received(self, data: bytes, addr: tuple[str, int]) -> None:
        try:
            payload = json.loads(data.decode("utf-8", errors="ignore"))
            if isinstance(payload, dict):
                self.registry.on_udp_packet(payload, addr)
        except Exception:
            pass


class DeviceRegistry:
    """Tracks multiple real M5StickS3 hardware units, local Emulator, and Zero-Config Studio Pairings."""

    def __init__(
        self,
        get_emulator_status: Callable[[], dict],
        on_change: Optional[Callable[[list[dict]], None]] = None,
        on_pairing_change: Optional[Callable[[dict], None]] = None,
    ) -> None:
        self.get_emulator_status = get_emulator_status
        self.on_change = on_change
        self.on_pairing_change = on_pairing_change

        self._wifi_devices: dict[str, dict[str, Any]] = {}
        self._known_versions: dict[str, str] = {}
        self._paired: dict[str, dict[str, Any]] = self._load_paired()
        self._pending_pairs: dict[str, dict[str, Any]] = {}
        self._pair_ack_waiters: dict[str, asyncio.Future] = {}

        self._transport: Optional[asyncio.DatagramTransport] = None
        self._watchdog_task: Optional[asyncio.Task] = None

    def _load_paired(self) -> dict[str, dict[str, Any]]:
        if PAIRED_DEVICES_JSON.exists():
            try:
                data = json.loads(PAIRED_DEVICES_JSON.read_text())
                if isinstance(data, dict):
                    return data
            except Exception:
                pass
        return {}

    def _save_paired(self) -> None:
        PAIRED_DEVICES_JSON.write_text(json.dumps(self._paired, indent=2))

    def _studio_info(self) -> dict[str, Any]:
        api_port = int(os.environ.get("MATOS_API_PORT", "8765"))
        host = detect_lan_ip()
        name = socket.gethostname().split(".")[0] or "MatOS Studio"
        return {
            "name": name,
            "host": host,
            "port": api_port,
            "audio_port": 8766,
            "ota_url": f"http://{host}:{api_port}/api/ota/matos.bin",
        }

    def _send_udp(self, addr: tuple[str, int], payload: dict[str, Any]) -> None:
        if not self._transport:
            return
        try:
            raw = json.dumps(payload, separators=(",", ":")).encode("utf-8")
            self._transport.sendto(raw, addr)
        except Exception:
            pass

    async def start(self) -> None:
        loop = asyncio.get_running_loop()
        try:
            self._transport, _ = await loop.create_datagram_endpoint(
                lambda: _DiscoveryUdpProtocol(self),
                local_addr=("0.0.0.0", DISCOVERY_UDP_PORT),
                allow_broadcast=True,
            )
        except OSError:
            self._transport = None
        self._watchdog_task = asyncio.create_task(self._watchdog_loop())

    async def stop(self) -> None:
        if self._watchdog_task and not self._watchdog_task.done():
            self._watchdog_task.cancel()
        if self._transport:
            self._transport.close()
            self._transport = None

    async def _watchdog_loop(self) -> None:
        prev_snapshot = ""
        try:
            while True:
                await asyncio.sleep(3.0)
                now = time.time()
                expired = [k for k, v in self._pending_pairs.items() if now - v["requested_at"] > PAIR_REQUEST_TTL_S]
                if expired:
                    for k in expired:
                        self._pending_pairs.pop(k, None)
                    self._emit_pairing()

                devs = self.list_devices()
                snap = json.dumps(
                    [
                        (
                            d["id"],
                            d["online"],
                            d["transports"],
                            d.get("ip"),
                            d.get("battery_pct"),
                            d.get("paired"),
                            d.get("version"),
                        )
                        for d in devs
                    ]
                )
                if snap != prev_snapshot:
                    prev_snapshot = snap
                    if self.on_change:
                        self.on_change(devs)
        except asyncio.CancelledError:
            pass

    def _emit_pairing(self) -> None:
        if self.on_pairing_change:
            self.on_pairing_change(self.get_pairing_state())
        if self.on_change:
            self.on_change(self.list_devices())

    def on_udp_packet(self, payload: dict[str, Any], addr: tuple[str, int]) -> None:
        cmd = str(payload.get("cmd") or "beacon")
        dev_id = str(payload.get("id") or "").strip()
        if not dev_id:
            return
        src_ip = str(payload.get("ip") or addr[0])
        if src_ip.startswith("10.0.2."):
            return

        studio = self._studio_info()

        # 1. Pairing request from stick (Settings -> Studio Pair; secret 4-digit code stays on the stick display!)
        if cmd == "pair_request":
            is_new = dev_id not in self._pending_pairs
            self._pending_pairs[dev_id] = {
                "id": dev_id,
                "name": str(payload.get("name") or dev_id),
                "code": "",
                "ip": src_ip,
                "addr": list(addr),
                "version": str(payload.get("version") or ""),
                "requested_at": time.time(),
            }
            # Reply immediately so stick knows a Studio host was found on the LAN!
            self._send_udp(
                addr,
                {
                    "cmd": "studio_seen",
                    "id": dev_id,
                    "studio": studio["name"],
                    "studio_name": studio["name"],
                    "host": studio["host"],
                },
            )
            if is_new:
                self._emit_pairing()
            return

        # 1b. Pairing PIN verification ACK from stick (ok: true/false)
        if cmd == "pair_ack":
            fut = self._pair_ack_waiters.pop(dev_id, None)
            if fut and not fut.done():
                fut.set_result(bool(payload.get("ok", False)))
            return

        # 2. Normal discovery beacon. Paired sticks send a fingerprint of their token (MatOS <= 0.10.96: the token itself).
        # MatOS 0.11.3+ also sends "token_hashes": the other Companions paired with the same stick (e.g. the web app).
        token = str(payload.get("token") or "")
        token_hash = str(payload.get("token_hash") or "")
        hashes = [token_hash] + [h for h in str(payload.get("token_hashes") or "").split(",") if h]
        has_token = bool(token or token_hash)
        paired_rec = self._paired.get(dev_id)
        stored = str(paired_rec.get("token") or "") if paired_rec else ""
        stored_fp = _token_fingerprint(stored).encode() if stored else b""
        is_paired = bool(
            stored
            and (
                (token and hmac.compare_digest(stored.encode(), token.encode()))
                or any(h and hmac.compare_digest(stored_fp, h.encode()) for h in hashes)
            )
        )

        is_new = dev_id not in self._wifi_devices
        prev_online = self._wifi_devices.get(dev_id, {}).get("online", False)
        raw_beacon_ver = str(payload.get("version") or "").strip()
        # MatOS <= 0.10.26 hardcoded "0.10.2" in the UDP beacon — never let it clobber a probed live version!
        existing_known = str(
            self._known_versions.get(dev_id)
            or (paired_rec.get("last_version") if paired_rec else "")
            or ""
        ).strip()
        effective_ver = existing_known if (raw_beacon_ver in ("", "0.10.2") and existing_known) else raw_beacon_ver
        self._wifi_devices[dev_id] = {
            "id": dev_id,
            "name": str(payload.get("name") or dev_id),
            "version": effective_ver,
            "ip": src_ip,
            "addr": addr,
            "ssid": str(payload.get("ssid") or ""),
            "battery_pct": int(payload.get("battery_pct") or 0),
            "usb": bool(payload.get("usb", False)),
            "paired_confirmed": is_paired,
            "last_seen": time.time(),
            "online": True,
        }

        # If stick is already paired to this Studio, keep its Studio host/port/OTA URL automatically synced
        if is_paired:
            paired_rec["last_ip"] = src_ip
            paired_rec["last_addr"] = list(addr)
            if effective_ver and effective_ver != "0.10.2":
                self._known_versions[dev_id] = effective_ver
                if paired_rec.get("last_version") != effective_ver:
                    paired_rec["last_version"] = effective_ver
                    self._save_paired()
            if payload.get("studio_host") != studio["host"]:
                self._send_udp(
                    addr,
                    {
                        "cmd": "studio_sync",
                        "id": dev_id,
                        "token": stored,
                        "studio": studio["name"],
                        "studio_name": studio["name"],
                        "host": studio["host"],
                        "port": studio["port"],
                        "audio_port": studio["audio_port"],
                    },
                )
            else:
                # Lightweight heartbeat ACK so stick knows Studio IS reachable on this exact Wi-Fi!
                self._send_udp(
                    addr,
                    {
                        "cmd": "studio_pong",
                        "id": dev_id,
                        "studio": studio["name"],
                        "host": studio["host"],
                        "port": studio["port"],
                    },
                )

        if (is_new or not prev_online) and self.on_change:
            self.on_change(self.list_devices())

    def get_all_tokens(self) -> dict[str, str]:
        return {dev_id: str(rec["token"]) for dev_id, rec in self._paired.items() if rec.get("token")}

    def get_pair_token(self, device_id: str, device_name: Optional[str] = None) -> Optional[str]:
        rec = self._paired.get(device_id)
        if not rec and device_name:
            rec = self._paired.get(device_name)
        return str(rec["token"]) if (rec and rec.get("token")) else None

    def record_device_version(self, device_id: str, version: str) -> None:
        v = str(version or "").strip()
        if not v or not device_id:
            return
        changed = self._known_versions.get(device_id) != v
        self._known_versions[device_id] = v
        if device_id in self._wifi_devices and self._wifi_devices[device_id].get("version") != v:
            self._wifi_devices[device_id]["version"] = v
            changed = True
        prec = self._paired.get(device_id)
        if prec and prec.get("last_version") != v:
            prec["last_version"] = v
            self._save_paired()
            changed = True
        if changed and self.on_change:
            self.on_change(self.list_devices())

    def record_paired_device(
        self,
        device_id: str,
        name: Optional[str] = None,
        token: Optional[str] = None,
        last_ip: Optional[str] = None,
        last_addr: Optional[list] = None,
    ) -> dict[str, Any]:
        prev = self._paired.get(device_id) or {}
        tok = token or secrets.token_hex(12)
        self._pending_pairs.pop(device_id, None)
        self._paired[device_id] = {
            "id": device_id,
            "name": name or prev.get("name") or device_id,
            "token": tok,
            "last_ip": last_ip or prev.get("last_ip"),
            "last_addr": last_addr or prev.get("last_addr"),
            "paired_at": time.time(),
        }
        self._save_paired()
        self._emit_pairing()
        return {"ok": True, "device": self._paired[device_id], "studio": self._studio_info()}

    async def approve_pairing_wifi(self, device_id: str, code: str) -> dict[str, Any]:
        req = self._pending_pairs.get(device_id)
        if not req:
            raise ValueError(f"No pending Wi-Fi pairing request for {device_id}")
        clean_code = code.strip()
        if len(clean_code) != 4 or not clean_code.isdigit():
            raise ValueError("Please enter the 4-digit pairing PIN from the stick display")

        studio = self._studio_info()
        token = secrets.token_hex(12)
        reply = {
            "cmd": "pair_approved",
            "id": device_id,
            "code": clean_code,
            "token": token,
            "studio": studio["name"],
            "studio_name": studio["name"],
            "host": studio["host"],
            "port": studio["port"],
            "audio_port": studio["audio_port"],
        }
        loop = asyncio.get_running_loop()
        fut: asyncio.Future = loop.create_future()
        self._pair_ack_waiters[device_id] = fut

        addr_list = req.get("addr")
        if isinstance(addr_list, list) and len(addr_list) == 2:
            target = (str(addr_list[0]), int(addr_list[1]))
            self._send_udp(target, reply)

        try:
            accepted = await asyncio.wait_for(fut, timeout=2.0)
        except asyncio.TimeoutError:
            self._pair_ack_waiters.pop(device_id, None)
            raise ValueError("No response from stick — make sure Settings → Studio Pair is active.")

        if not accepted:
            raise ValueError("Wrong 4-digit PIN! Please check the code on the stick display.")

        return self.record_paired_device(
            device_id=device_id,
            name=req.get("name") or device_id,
            token=token,
            last_ip=req.get("ip"),
            last_addr=req.get("addr"),
        )

    def reject_pairing(self, device_id: str) -> dict[str, Any]:
        req = self._pending_pairs.pop(device_id, None)
        if req:
            addr_list = req.get("addr")
            if isinstance(addr_list, list) and len(addr_list) == 2:
                self._send_udp((str(addr_list[0]), int(addr_list[1])), {"cmd": "pair_rejected", "id": device_id})
        self._emit_pairing()
        return {"ok": True}

    def unpair_device(self, device_id: str) -> dict[str, Any]:
        old = self._paired.pop(device_id, None)
        self._save_paired()
        w = self._wifi_devices.get(device_id)
        target_addr = w.get("addr") if (w and w.get("addr")) else None
        if not target_addr and old and isinstance(old.get("last_addr"), list) and len(old["last_addr"]) == 2:
            target_addr = (str(old["last_addr"][0]), int(old["last_addr"][1]))
        if target_addr and old and old.get("token"):
            # The stick only accepts an unpair that carries its pairing token
            msg = {"cmd": "unpair", "id": device_id, "token": old["token"]}
            self._send_udp(target_addr, msg)
            self._send_udp(target_addr, msg)
        if w:
            w["paired_confirmed"] = False
        self._emit_pairing()
        return {"ok": True}

    def forget_device(self, device_id: str, device_name: Optional[str] = None) -> dict[str, Any]:
        """Completely forget a stick: unpair over UDP, erase from paired_devices.json & live cache."""
        keys = {device_id}
        if device_name:
            keys.add(device_name)
        for k in list(keys):
            old = self._paired.pop(k, None)
            self._pending_pairs.pop(k, None)
            w = self._wifi_devices.pop(k, None)
            target_addr = w.get("addr") if (w and w.get("addr")) else None
            if not target_addr and old and isinstance(old.get("last_addr"), list) and len(old["last_addr"]) == 2:
                target_addr = (str(old["last_addr"][0]), int(old["last_addr"][1]))
            if target_addr and old and old.get("token"):
                msg = {"cmd": "unpair", "id": k, "token": old["token"]}
                self._send_udp(target_addr, msg)
                self._send_udp(target_addr, msg)
        self._save_paired()
        self._emit_pairing()
        return {"ok": True, "forgotten": device_id}

    def get_pairing_state(self) -> dict[str, Any]:
        now = time.time()
        pending = [
            {
                "id": v["id"],
                "name": v["name"],
                "code": v["code"],
                "ip": v["ip"],
                "version": v["version"],
                "requested_at": v["requested_at"],
            }
            for v in self._pending_pairs.values()
            if now - v["requested_at"] <= PAIR_REQUEST_TTL_S
        ]
        paired = [
            {
                "id": v["id"],
                "name": v["name"],
                "last_ip": v.get("last_ip"),
                "paired_at": v.get("paired_at"),
            }
            for v in self._paired.values()
        ]
        return {
            "studio": self._studio_info(),
            "paired": paired,
            "pending": pending,
        }

    def list_devices(self) -> list[dict[str, Any]]:
        now = time.time()
        devices: dict[str, dict[str, Any]] = {}

        # 1. Local Emulator (Develop)
        emu = self.get_emulator_status()
        hw = emu.get("hardware") or {}
        bat_mv = hw.get("battery_mv", 4120)
        emu_bat_pct = max(0, min(100, round(((bat_mv - 3300) / 900) * 100)))
        emu_fw = emu.get("firmware") or {}
        devices["emulator"] = {
            "id": "emulator",
            "name": "Emulator (Develop)",
            "kind": "emulator",
            "online": bool(emu.get("running", False)),
            "paired": True,
            "transports": ["cosim"] if emu.get("running") else [],
            "ip": "127.0.0.1:18080" if emu.get("running") else None,
            "ssid": (emu.get("wifi") or {}).get("ssid"),
            "version": (emu_fw.get("meta") or {}).get("version") or emu_fw.get("filename") or "",
            "battery_pct": emu_bat_pct,
            "usb": bool(hw.get("usb_connected", True)),
            "ble_address": None,
            "ble_connected": False,
            "usb_port": None,
            "last_seen": now if emu.get("running") else None,
        }

        # 2. Seed known paired sticks (so they stay visible & paired while offline)
        for dev_id, prec in self._paired.items():
            devices[dev_id] = {
                "id": dev_id,
                "name": prec.get("name") or dev_id,
                "kind": "hardware",
                "online": False,
                "paired": True,
                "transports": [],
                "ip": prec.get("last_ip"),
                "ssid": None,
                "version": str(prec.get("last_version") or self._known_versions.get(dev_id) or ""),
                "battery_pct": None,
                "usb": False,
                "ble_address": None,
                "ble_connected": False,
                "usb_port": None,
                "last_seen": None,
            }

        # 3. Auto-discovered Wi-Fi MatOS sticks
        for dev_id, info in self._wifi_devices.items():
            online = (now - info["last_seen"]) < WIFI_OFFLINE_AFTER_S
            info["online"] = online
            is_paired = dev_id in self._paired
            known_ver = str(
                self._known_versions.get(dev_id)
                or (self._paired.get(dev_id) or {}).get("last_version")
                or ""
            ).strip()
            wifi_ver = str(info.get("version") or "").strip()
            resolved_ver = known_ver if (known_ver and (not online or wifi_ver in ("", "0.10.2"))) else (wifi_ver or known_ver)
            devices[dev_id] = {
                "id": dev_id,
                "name": info["name"],
                "kind": "hardware",
                "online": online,
                "paired": is_paired,
                "transports": ["wifi"] if online else [],
                "ip": info["ip"],
                "ssid": info["ssid"],
                "version": resolved_ver,
                "battery_pct": info["battery_pct"],
                "usb": info["usb"],
                "ble_address": None,
                "ble_connected": False,
                "usb_port": None,
                "last_seen": info["last_seen"],
            }

        for d in devices.values():
            if d["kind"] == "emulator":
                d["active_transport"] = "cosim" if d["online"] else None
            elif d.get("ip") and "wifi" in d["transports"]:
                d["active_transport"] = "wifi"
            else:
                d["active_transport"] = None

        return sorted(
            devices.values(),
            key=lambda d: (
                0 if (d["kind"] == "hardware" and d["online"]) else (1 if d["kind"] == "emulator" else 2),
                0 if d.get("paired") else 1,
                d["name"],
            ),
        )
