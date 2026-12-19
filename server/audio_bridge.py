"""Wi-Fi Push-to-Talk audio receiver and Wispr Flow hotkey bridge for MatOS Studio (local development only).

Receives live 16 kHz 16-bit mono PCM from MatOS over Wi-Fi UDP (port 8766) — identical for esp-emu and a real
M5StickS3 — computes a live level, keeps the latest Push-to-Talk utterance as WAV, and broadcasts PCM + status to
the Studio UI. Bluetooth LE is handled by the browser (Web Bluetooth); the browser forwards Bluetooth PTT presses to
`press_wispr_key()` so Wispr Flow works for both transports.
"""

from __future__ import annotations

import asyncio
import ctypes
import io
import math
import platform
import struct
import time
import wave
from typing import Callable, Optional

# macOS CoreGraphics hotkey synthesizer for Wispr Flow Push-to-Talk trigger
_WISPR_KEYS = {
    "fn": (63, 0x00800000),            # kVK_Function + kCGEventFlagMaskSecondaryFn
    "right_option": (61, 0x00080000),  # kVK_RightOption + kCGEventFlagMaskAlternate
    "right_command": (55, 0x00100000), # kVK_Command + kCGEventFlagMaskCommand
}

# A browser-held Wispr key is released automatically if no release arrives (tab closed mid-PTT, lost BLE link)
WISPR_KEY_MAX_HOLD_S = 60.0


def _macos_send_hotkey(key_name: str, pressed: bool) -> bool:
    """Synthesize a modifier/hotkey press or release on macOS (requires Accessibility permission)."""
    if platform.system() != "Darwin":
        return False
    keycode, flag_mask = _WISPR_KEYS.get(key_name, _WISPR_KEYS["fn"])
    try:
        cg = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
        cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        cg.CGEventCreateKeyboardEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint16, ctypes.c_bool]
        cg.CGEventCreateKeyboardEvent.restype = ctypes.c_void_p
        cg.CGEventSetFlags.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
        cg.CGEventPost.argtypes = [ctypes.c_uint32, ctypes.c_void_p]
        cf.CFRelease.argtypes = [ctypes.c_void_p]

        ev = cg.CGEventCreateKeyboardEvent(None, keycode, bool(pressed))
        if not ev:
            return False
        cg.CGEventSetFlags(ev, flag_mask if pressed else 0)
        cg.CGEventPost(0, ev)  # kCGHIDEventTap = 0
        cf.CFRelease(ev)
        return True
    except Exception:
        return False


UDP_AUDIO_PORT = 8766
DEFAULT_SAMPLE_RATE = 16000


def _compute_rms(pcm: bytes) -> float:
    """Compute DC-removed, logarithmic dB-scaled audio level (0.0 at -52 dBFS -> 1.0 at -6 dBFS)."""
    n = len(pcm) // 2
    if n <= 0:
        return 0.0
    samples = struct.unpack(f"<{n}h", pcm[: n * 2])
    mean = sum(samples) / n
    acc = sum((s - mean) * (s - mean) for s in samples)
    rms_norm = math.sqrt(acc / n) / 32768.0
    if rms_norm <= 1e-5:
        return 0.0
    db = 20.0 * math.log10(rms_norm)
    return max(0.0, min(1.0, (db + 52.0) / 46.0))


def pcm_to_wav(pcm: bytes, sample_rate: int = DEFAULT_SAMPLE_RATE) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


class _UdpAudioProtocol(asyncio.DatagramProtocol):
    def __init__(self, bridge: "AudioCompanionBridge") -> None:
        self.bridge = bridge

    def datagram_received(self, data: bytes, addr) -> None:
        # Header: 'M', 'T', seq (u16 LE), flags (u8), rate_khz (u8), PCM payload
        if len(data) < 6 or data[0:2] != b"MT":
            return
        _seq, flags, rate_khz = struct.unpack_from("<HBB", data, 2)
        pcm = data[6:]
        ptt_active = bool(flags & 0x01)
        end_of_ptt = bool(flags & 0x02)
        rate = (rate_khz * 1000) if rate_khz >= 8 else DEFAULT_SAMPLE_RATE
        self.bridge.ingest_audio(
            pcm=pcm,
            source=f"wifi:{addr[0]}",
            sample_rate=rate,
            ptt_active=ptt_active,
            end_of_ptt=end_of_ptt,
        )


class AudioCompanionBridge:
    """Manages Wi-Fi UDP Push-to-Talk audio reception and the Wispr Flow hotkey."""

    def __init__(
        self,
        on_status: Optional[Callable[[dict], None]] = None,
        on_pcm: Optional[Callable[[bytes, int], None]] = None,
    ) -> None:
        self.on_status = on_status
        self.on_pcm = on_pcm

        self._transport: Optional[asyncio.DatagramTransport] = None
        self.udp_port = UDP_AUDIO_PORT

        self.ptt_active = False
        self.active_source: Optional[str] = None
        self.sample_rate = DEFAULT_SAMPLE_RATE
        self.rms_level = 0.0
        self.wave_history: list[float] = [0.0] * 24
        self.packets_received = 0
        self.bytes_received = 0
        self.last_packet_at = 0.0

        # Keep latest PTT recording (up to 30s at 16kHz mono = ~960 KB)
        self._current_rec = bytearray()
        self.last_recording_pcm = b""
        self.last_recording_rate = DEFAULT_SAMPLE_RATE
        self.last_recording_at: Optional[float] = None

        self._timeout_task: Optional[asyncio.Task] = None

        # Optional Wispr Flow macOS Hotkey Trigger on M5 Push-to-Talk
        self.wispr_enabled = False
        self.wispr_hotkey = "fn"  # "fn" | "right_option" | "right_command"
        self._wispr_key_down = False
        self._wispr_key_down_at = 0.0
        self.wispr_last_ok: Optional[bool] = None

    async def start(self) -> None:
        loop = asyncio.get_running_loop()
        try:
            self._transport, _ = await loop.create_datagram_endpoint(
                lambda: _UdpAudioProtocol(self),
                local_addr=("0.0.0.0", self.udp_port),
            )
        except OSError:
            self._transport = None
        self._timeout_task = asyncio.create_task(self._ptt_watchdog())

    async def stop(self) -> None:
        if self._timeout_task and not self._timeout_task.done():
            self._timeout_task.cancel()
        if self._transport:
            self._transport.close()
            self._transport = None
        self._release_wispr_key()

    async def _ptt_watchdog(self) -> None:
        try:
            while True:
                await asyncio.sleep(0.12)
                if self.ptt_active and (time.monotonic() - self.last_packet_at > 0.35):
                    self._finish_ptt()
                if self._wispr_key_down and (time.monotonic() - self._wispr_key_down_at > WISPR_KEY_MAX_HOLD_S):
                    self._release_wispr_key()
                    self._emit_status()
        except asyncio.CancelledError:
            pass

    def _press_wispr_key(self) -> None:
        if not self.wispr_enabled or self._wispr_key_down:
            return
        self.wispr_last_ok = _macos_send_hotkey(self.wispr_hotkey, True)
        self._wispr_key_down = bool(self.wispr_last_ok)
        self._wispr_key_down_at = time.monotonic()

    def _release_wispr_key(self) -> None:
        if self._wispr_key_down:
            _macos_send_hotkey(self.wispr_hotkey, False)
            self._wispr_key_down = False

    def set_wispr_config(self, enabled: Optional[bool] = None, hotkey: Optional[str] = None) -> dict:
        if enabled is not None:
            self.wispr_enabled = bool(enabled)
            if not self.wispr_enabled:
                self._release_wispr_key()
        if hotkey is not None and hotkey in _WISPR_KEYS:
            self._release_wispr_key()
            self.wispr_hotkey = hotkey
        self._emit_status()
        return self.get_status()

    def press_wispr_key(self, pressed: bool) -> dict:
        """Push-to-Talk press/release forwarded by the browser (Bluetooth LE PTT)."""
        if pressed:
            self._press_wispr_key()
        else:
            self._release_wispr_key()
        self._emit_status()
        return {"ok": True, "key_down": self._wispr_key_down, "last_ok": self.wispr_last_ok}

    def _finish_ptt(self) -> None:
        self.ptt_active = False
        self.rms_level = 0.0
        self.wave_history = [0.0] * 24
        self._release_wispr_key()
        if len(self._current_rec) > 320:
            self.last_recording_pcm = bytes(self._current_rec)
            self.last_recording_rate = self.sample_rate
            self.last_recording_at = time.time()
        self._current_rec.clear()
        self._emit_status()

    def _emit_status(self) -> None:
        if self.on_status:
            self.on_status(self.get_status())

    def ingest_audio(
        self,
        pcm: bytes,
        source: str,
        sample_rate: int = DEFAULT_SAMPLE_RATE,
        ptt_active: bool = True,
        end_of_ptt: bool = False,
    ) -> None:
        now = time.monotonic()
        if end_of_ptt:
            self._finish_ptt()
            return

        if not self.ptt_active and ptt_active:
            self._current_rec.clear()
            self.ptt_active = True
            self._press_wispr_key()

        self.active_source = source
        self.sample_rate = sample_rate
        self.last_packet_at = now
        self.packets_received += 1
        self.bytes_received += len(pcm)

        if pcm:
            lvl = _compute_rms(pcm)
            self.rms_level = lvl
            self.wave_history = (self.wave_history[1:] + [round(lvl, 3)])[-24:]
            if len(self._current_rec) < 960_000:
                self._current_rec.extend(pcm)
            if self.on_pcm:
                self.on_pcm(pcm, sample_rate)

        self._emit_status()

    def get_status(self) -> dict:
        rec_duration = (
            round(len(self.last_recording_pcm) / (2 * self.last_recording_rate), 2)
            if self.last_recording_pcm
            else 0.0
        )
        return {
            "udp_port": self.udp_port,
            "udp_listening": self._transport is not None,
            "ptt_active": self.ptt_active,
            "active_source": self.active_source,
            "sample_rate": self.sample_rate,
            "rms_level": round(self.rms_level, 3),
            "wave_history": self.wave_history,
            "packets_received": self.packets_received,
            "bytes_received": self.bytes_received,
            "has_recording": len(self.last_recording_pcm) > 0,
            "recording_duration_s": rec_duration,
            "recording_at": self.last_recording_at,
            "wispr": {
                "enabled": self.wispr_enabled,
                "hotkey": self.wispr_hotkey,
                "key_down": self._wispr_key_down,
                "last_ok": self.wispr_last_ok,
            },
        }

    def get_recording_wav(self) -> Optional[bytes]:
        if not self.last_recording_pcm:
            return None
        return pcm_to_wav(self.last_recording_pcm, self.last_recording_rate)
