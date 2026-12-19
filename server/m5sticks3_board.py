"""M5StickS3 virtual board implementation over esp-emu's --cosim-tcp protocol.

Models the real M5Stack M5StickS3 (Model K150, ESP32-S3-PICO-1-N8R8) peripherals:
- ST7789P3/V2 135x240 IPS TFT LCD over SPI (CS=41, DC=45, RST=21, BL=38)
- Physical Buttons: BtnA / KEY1 (GPIO 11, active-low), BtnB / KEY2 (GPIO 12, active-low)
- Internal I2C Bus (SDA=47, SCL=48):
    - BMI270 6-axis IMU (0x68) with live pitch/roll/yaw/shake state
    - M5PM1 Power Management IC (0x6E) with battery/USB/pwrkey/LCD-pwr/speaker-en
    - ES8311 Mono Audio Codec (0x18)
- I2S Audio (DOUT=14, DIN=16)
- Infrared (IR-TX=46 edge capture, IR-RX=42 NEC waveform injection)
"""

from __future__ import annotations

import math
import struct
import threading
import time
from collections import deque
from dataclasses import dataclass, field
from typing import Callable, Optional

import cosim_wire as wire

# Official M5StickS3 (K150) Pinout
PIN_LCD_MOSI = 39
PIN_LCD_SCLK = 40
PIN_LCD_CS = 41
PIN_LCD_DC = 45
PIN_LCD_RST = 21
PIN_LCD_BL = 38

PIN_BTN_A = 11  # Front main button (active-low, external pull-up)
PIN_BTN_B = 12  # Side aux button (active-low, external pull-up)

PIN_I2C_SDA = 47
PIN_I2C_SCL = 48

PIN_I2S_DOUT = 14
PIN_I2S_WS = 15
PIN_I2S_DIN = 16
PIN_I2S_BCK = 17
PIN_I2S_MCK = 18

PIN_IR_TX = 46
PIN_IR_RX = 42

I2C_ADDR_ES8311 = 0x18
I2C_ADDR_BMI270 = 0x68
I2C_ADDR_M5PM1 = 0x6E

# ST7789V2/P3 Display constants for M5StickS3
GRAM_W = 240
GRAM_H = 320
PANEL_W = 135
PANEL_H = 240
PANEL_OFFSET_X = 52
PANEL_OFFSET_Y = 40


def _build_rgb565_lut() -> tuple[list[bytes], list[bytes]]:
    """Precompute RGB565 -> RGBA8888 lookup tables (normal and BGR-swapped)."""
    rgb_lut = [b""] * 65536
    bgr_lut = [b""] * 65536
    for p in range(65536):
        r = ((p >> 8) & 0xF8) | (p >> 13)
        g = ((p >> 3) & 0xFC) | ((p >> 9) & 0x03)
        b = ((p << 3) & 0xF8) | ((p >> 2) & 0x07)
        rgb_lut[p] = bytes((r, g, b, 255))
        bgr_lut[p] = bytes((b, g, r, 255))
    return rgb_lut, bgr_lut


_RGB565_LUT, _BGR565_LUT = _build_rgb565_lut()


class St7789Panel:
    """Accurate ST7789V2/P3 240x320 GRAM controller with M5StickS3 135x240 viewport."""

    def __init__(self, dc_pin: int = PIN_LCD_DC, panel_inverted: bool = True):
        self.dc_pin = dc_pin
        self.panel_inverted = panel_inverted
        self.gram = bytearray(GRAM_W * GRAM_H * 4)
        self.lock = threading.Lock()
        self.reset()

    def reset(self) -> None:
        with self.lock:
            self.cmd: Optional[int] = None
            self.args = bytearray()
            self.xs, self.xe = 0, GRAM_W - 1
            self.ys, self.ye = 0, GRAM_H - 1
            self.x, self.y = 0, 0
            self.madctl = 0x00
            self.inverted = False
            self.sleep = True
            self.display_on = False
            self.odd = b""
            self.frame_seq = 0
            self.dirty = False
            self.transfers = 0
            self.min_x, self.max_x = GRAM_W, -1
            self.min_y, self.max_y = GRAM_H, -1
            # Fill opaque black
            for i in range(0, len(self.gram), 4):
                self.gram[i] = 0
                self.gram[i + 1] = 0
                self.gram[i + 2] = 0
                self.gram[i + 3] = 255

    def transfer(self, t: dict) -> Optional[bytes]:
        self.transfers += 1
        if 6 in t:  # SPI command phase
            phase = wire.decode(t[6])
            data = phase.get(3, b"")
            if data:
                self._command(data[-1])

        tx = t.get(3, b"")
        rx_len = t.get(4, 0)
        dc_high = (t.get(5, 0) >> self.dc_pin) & 1

        if tx:
            if dc_high:
                self._data(tx)
            else:
                for b in tx:
                    self._command(b)

        if rx_len:
            return self._read(rx_len)
        return None

    def _read(self, rx_len: int) -> bytes:
        # ST7789 RDDID (0x04) returns dummy + 0x85, 0x85, 0x52
        if self.cmd == 0x04:
            resp = bytes([0x00, 0x85, 0x85, 0x52])
            return (resp + bytes(rx_len))[:rx_len]
        if self.cmd == 0x09:  # RDDST
            resp = bytes([0x00, 0x00, 0x61, 0x00, 0x00])
            return (resp + bytes(rx_len))[:rx_len]
        if self.cmd == 0x0A:  # RDDPM
            return bytes([0x9C] * rx_len)
        if self.cmd == 0x0B:  # RDDMADCTL
            return bytes([self.madctl] * rx_len)
        if self.cmd == 0x0C:  # RDDCOLMOD
            return bytes([0x55] * rx_len)
        if self.cmd == 0xDA:  # RDID1
            return bytes([0x85] * rx_len)
        if self.cmd == 0xDB:  # RDID2
            return bytes([0x85] * rx_len)
        if self.cmd == 0xDC:  # RDID3
            return bytes([0x52] * rx_len)
        return bytes(rx_len)

    def _command(self, c: int) -> None:
        self._flush_args()
        self.cmd = c
        self.args = bytearray()
        if c == 0x01:  # SWRESET
            self.reset()
        elif c == 0x10:  # SLPIN
            self.sleep = True
        elif c == 0x11:  # SLPOUT
            self.sleep = False
        elif c == 0x20:  # INVOFF
            self.inverted = False
        elif c == 0x21:  # INVON
            self.inverted = True
        elif c == 0x28:  # DISPOFF
            self.display_on = False
            self.dirty = True
        elif c == 0x29:  # DISPON
            self.display_on = True
            self.dirty = True
        elif c == 0x2C:  # RAMWR
            self.x, self.y = self.xs, self.ys
            self.odd = b""
        elif c == 0x3C:  # RAMWRC
            pass

    def _data(self, tx: bytes) -> None:
        if self.cmd in (0x2C, 0x3C):
            self._pixels(tx)
        else:
            self.args += tx
            # Apply single-byte parameter commands immediately too
            if self.cmd == 0x36 and len(self.args) >= 1:
                self.madctl = self.args[0]

    def _flush_args(self) -> None:
        a = self.args
        if self.cmd == 0x2A and len(a) >= 4:
            self.xs = (a[0] << 8) | a[1]
            self.xe = (a[2] << 8) | a[3]
        elif self.cmd == 0x2B and len(a) >= 4:
            self.ys = (a[0] << 8) | a[1]
            self.ye = (a[2] << 8) | a[3]
        elif self.cmd == 0x36 and len(a) >= 1:
            self.madctl = a[0]

    def _pixels(self, tx: bytes) -> None:
        buf = self.odd + tx if self.odd else tx
        n = len(buf) & ~1
        self.odd = buf[n:]
        if n == 0:
            return

        madctl = self.madctl
        my = bool(madctl & 0x80)
        mx = bool(madctl & 0x40)
        mv = bool(madctl & 0x20)
        lut = _BGR565_LUT if (madctl & 0x08) else _RGB565_LUT
        eff_inv = 0xFFFF if (self.inverted != self.panel_inverted) else 0x0000

        xs, xe, ys, ye = self.xs, self.xe, self.ys, self.ye
        x, y = self.x, self.y
        gram = self.gram
        min_x, max_x = self.min_x, self.max_x
        min_y, max_y = self.min_y, self.max_y

        with self.lock:
            if mv:
                for i in range(0, n, 2):
                    p = ((buf[i] << 8) | buf[i + 1]) ^ eff_inv
                    gx = (GRAM_W - 1 - y) if mx else y
                    gy = (GRAM_H - 1 - x) if my else x
                    if 0 <= gx < GRAM_W and 0 <= gy < GRAM_H:
                        o = (gy * GRAM_W + gx) * 4
                        gram[o : o + 4] = lut[p]
                        if gx < min_x: min_x = gx
                        if gx > max_x: max_x = gx
                        if gy < min_y: min_y = gy
                        if gy > max_y: max_y = gy
                    x += 1
                    if x > xe:
                        x = xs
                        y += 1
                        if y > ye:
                            y = ys
                            self.frame_seq += 1
            else:
                for i in range(0, n, 2):
                    p = ((buf[i] << 8) | buf[i + 1]) ^ eff_inv
                    gx = (GRAM_W - 1 - x) if mx else x
                    gy = (GRAM_H - 1 - y) if my else y
                    if 0 <= gx < GRAM_W and 0 <= gy < GRAM_H:
                        o = (gy * GRAM_W + gx) * 4
                        gram[o : o + 4] = lut[p]
                        if gx < min_x: min_x = gx
                        if gx > max_x: max_x = gx
                        if gy < min_y: min_y = gy
                        if gy > max_y: max_y = gy
                    x += 1
                    if x > xe:
                        x = xs
                        y += 1
                        if y > ye:
                            y = ys
                            self.frame_seq += 1

            self.x, self.y = x, y
            self.min_x, self.max_x = min_x, max_x
            self.min_y, self.max_y = min_y, max_y
            self.dirty = True

    def snapshot_rgba(self, offset_mode: str = "auto") -> bytes:
        """Return 135x240 RGBA8888 bytes for the M5StickS3 display."""
        ox, oy = PANEL_OFFSET_X, PANEL_OFFSET_Y
        if offset_mode == "raw":
            ox, oy = 0, 0
        elif offset_mode == "auto":
            # If firmware has only ever drawn inside (0..134, 0..239) and never touched x>=52+...
            # wait: if max_x < 135 and min_x < 20, firmware probably omitted offset (52,40).
            if self.max_x >= 0 and self.min_x < 16 and self.max_x < PANEL_W and self.min_y < 16:
                ox, oy = 0, 0

        out = bytearray(PANEL_W * PANEL_H * 4)
        row_bytes = PANEL_W * 4
        with self.lock:
            gram = self.gram
            for row in range(PANEL_H):
                src = ((oy + row) * GRAM_W + ox) * 4
                dst = row * row_bytes
                out[dst : dst + row_bytes] = gram[src : src + row_bytes]
            self.dirty = False
        return bytes(out)


@dataclass
class ImuState:
    pitch_deg: float = 0.0   # -180..180
    roll_deg: float = 0.0    # -180..180
    yaw_deg: float = 0.0     # -180..180
    gyro_x: float = 0.0      # deg/s
    gyro_y: float = 0.0      # deg/s
    gyro_z: float = 0.0      # deg/s
    shake_until: float = 0.0
    temp_c: float = 25.0
    gyro_until: float = 0.0
    last_angle_ts: float = 0.0
    slide_start: float = 0.0
    slide_duration: float = 0.8
    slide_distance_m: float = 0.0


class Bmi270Device:
    """Emulated Bosch BMI270 6-axis IMU on I2C 0x68."""

    ACC_RANGE_LSB = {0x00: 16384.0, 0x01: 8192.0, 0x02: 4096.0, 0x03: 2048.0}
    GYR_RANGE_LSB = {0x00: 16.384, 0x01: 32.768, 0x02: 65.536, 0x03: 131.072, 0x04: 262.144}

    def __init__(self, state: ImuState):
        self.state = state
        self.regs = bytearray(256)
        self.cursor = 0
        self.sensor_time = 0
        self.reset()

    def reset(self) -> None:
        self.regs[:] = bytes(256)
        self.regs[0x00] = 0x24  # CHIP_ID
        self.regs[0x02] = 0x00  # ERR_REG
        self.regs[0x03] = 0xC0  # STATUS (drdy_acc | drdy_gyr)
        self.regs[0x21] = 0x01  # INTERNAL_STATUS = init_ok
        self.regs[0x40] = 0xA8  # ACC_CONF
        self.regs[0x41] = 0x02  # ACC_RANGE = +/-8g default
        self.regs[0x42] = 0xA9  # GYR_CONF
        self.regs[0x43] = 0x00  # GYR_RANGE = +/-2000 dps default
        self.regs[0x7C] = 0x03  # PWR_CONF
        self.regs[0x7D] = 0x0E  # PWR_CTRL (acc + gyr + temp enabled)
        self.cursor = 0

    def _compute_sample(self) -> bytes:
        s = self.state
        pitch = math.radians(s.pitch_deg)
        roll = math.radians(s.roll_deg)

        # Gravity vector projected into real M5StickS3 BMI270 body frame (+Y points left)
        ax = -math.sin(pitch)
        ay = -math.sin(roll) * math.cos(pitch)
        az = math.cos(roll) * math.cos(pitch)

        now = time.monotonic()
        if now < s.gyro_until:
            gx, gy, gz = s.gyro_x, s.gyro_y, s.gyro_z
        else:
            gx, gy, gz = 0.0, 0.0, 0.0

        if time.monotonic() < s.shake_until:
            phase = time.monotonic() * 45.0
            ax += 2.6 * math.sin(phase)
            ay += 2.2 * math.cos(phase * 1.3)
            az += 1.5 * math.sin(phase * 0.7)
            gx += 280.0 * math.sin(phase)
            gy += 240.0 * math.cos(phase)

        # Physically exact linear slide pulse along stick's Y-axis:
        # a(t) = A * sin(2*pi*t/T), where A = 2*pi*distance_m / T^2 => exact displacement = distance_m!
        if s.slide_distance_m != 0.0:
            elapsed = time.monotonic() - s.slide_start
            T = max(0.2, s.slide_duration)
            if 0.0 <= elapsed <= T:
                amp_mps2 = (2.0 * math.pi * s.slide_distance_m) / (T * T)
                ay += (amp_mps2 * math.sin(2.0 * math.pi * elapsed / T)) / 9.80665
            elif elapsed > T:
                s.slide_distance_m = 0.0

        acc_lsb = self.ACC_RANGE_LSB.get(self.regs[0x41] & 0x03, 4096.0)
        gyr_lsb = self.GYR_RANGE_LSB.get(self.regs[0x43] & 0x07, 16.384)

        def clamp16(v: float) -> int:
            return max(-32768, min(32767, int(round(v))))

        return struct.pack(
            "<6h",
            clamp16(ax * acc_lsb),
            clamp16(ay * acc_lsb),
            clamp16(az * acc_lsb),
            clamp16(gx * gyr_lsb),
            clamp16(gy * gyr_lsb),
            clamp16(gz * gyr_lsb),
        )

    def xfer(self, write: bytes, read_len: int) -> tuple[bool, bytes]:
        if write:
            reg = write[0]
            data = write[1:]
            if reg == 0x5E:
                # Config file burst upload — absorb cleanly & mark init_ok
                self.regs[0x21] = 0x01
            elif reg == 0x7E and data and data[0] == 0xB6:
                # Soft reset
                self.reset()
            else:
                for i, b in enumerate(data):
                    addr = (reg + i) & 0xFF
                    if addr not in (0x00, 0x21):
                        self.regs[addr] = b
                    if addr == 0x59 and b == 0x01:
                        # INIT_CTRL=1 finishes config load
                        self.regs[0x21] = 0x01
            self.cursor = reg
            if read_len == 0:
                return True, b""

        sample = self._compute_sample()
        self.sensor_time = (self.sensor_time + 25) & 0xFFFFFF
        temp_raw = int((self.state.temp_c - 23.0) * 512.0)

        out = bytearray()
        for _ in range(read_len):
            a = self.cursor
            self.cursor = (self.cursor + 1) & 0xFF
            if 0x0C <= a <= 0x17:
                out.append(sample[a - 0x0C])
            elif a == 0x18:
                out.append(self.sensor_time & 0xFF)
            elif a == 0x19:
                out.append((self.sensor_time >> 8) & 0xFF)
            elif a == 0x1A:
                out.append((self.sensor_time >> 16) & 0xFF)
            elif a == 0x22:
                out.append(temp_raw & 0xFF)
            elif a == 0x23:
                out.append((temp_raw >> 8) & 0xFF)
            else:
                out.append(self.regs[a])
        return True, bytes(out)


@dataclass
class PowerState:
    battery_mv: int = 4120
    usb_connected: bool = True
    lcd_power: bool = True
    speaker_enable: bool = False
    pwr_btn_pressed: bool = False
    pwr_btn_clicked: bool = False


class M5Pm1Device:
    """Emulated M5Stack M5PM1 Power Management IC on I2C 0x6E."""

    def __init__(self, state: PowerState, on_power_off: Optional[Callable[[], None]] = None):
        self.state = state
        self.on_power_off = on_power_off
        self.regs = bytearray(256)
        self.cursor = 0
        self.reset()

    def reset(self) -> None:
        self.regs[:] = bytes(256)
        self.regs[0x00] = 0x50  # DEVICE_ID_L (0x2050 little-endian)
        self.regs[0x01] = 0x20  # DEVICE_ID_H
        self.regs[0x04] = 0x05  # PWR_SRC: VIN + VBAT
        self.regs[0x05] = 0x01  # WAKE_SRC
        self.regs[0x06] = 0x07  # PWR_CFG: CHG_EN | DCDC_EN | LDO_EN
        self.regs[0x10] = 0x0C  # GPIO_MODE: GPIO2/3 output
        self.regs[0x11] = 0x04  # GPIO_OUT: GPIO2 (LCD power) HIGH
        self.regs[0x12] = 0x04  # GPIO_IN
        self.cursor = 0

    def xfer(self, write: bytes, read_len: int) -> tuple[bool, bytes]:
        if write:
            reg = write[0]
            for i, b in enumerate(write[1:]):
                addr = (reg + i) & 0xFF
                self.regs[addr] = b
                if addr == 0x0C and b == 0xA1:
                    # SYS_CMD: KEY=0xA | CMD=0x1 -> Hardware Power-Off
                    self.state.lcd_power = False
                    if self.on_power_off:
                        self.on_power_off()
                elif addr == 0x11:
                    self.state.lcd_power = bool(b & 0x04)
                    self.state.speaker_enable = bool(b & 0x08)
                elif addr in (0x40, 0x41, 0x42):
                    # Write-1-to-clear or write clears IRQ status
                    self.state.pwr_btn_clicked = False
            self.cursor = reg
            if read_len == 0:
                return True, b""

        pwr_src = (0x01 if self.state.usb_connected else 0x00) | 0x04
        vin_mv = 5020 if self.state.usb_connected else 0
        vbat_mv = max(3000, min(4250, self.state.battery_mv))

        out = bytearray()
        for _ in range(read_len):
            a = self.cursor
            self.cursor = (self.cursor + 1) & 0xFF
            if a == 0x04:
                out.append(pwr_src)
            elif a == 0x12:
                out.append(self.regs[0x11])
            elif a == 0x22:
                out.append(vbat_mv & 0xFF)
            elif a == 0x23:
                out.append((vbat_mv >> 8) & 0xFF)
            elif a == 0x24:
                out.append(vin_mv & 0xFF)
            elif a == 0x25:
                out.append((vin_mv >> 8) & 0xFF)
            elif a == 0x26:
                out.append((5000 & 0xFF) if (self.regs[0x06] & 0x08) else 0)
            elif a == 0x27:
                out.append(((5000 >> 8) & 0xFF) if (self.regs[0x06] & 0x08) else 0)
            elif a == 0x40:
                val = 0x01 if (self.state.pwr_btn_pressed or self.state.pwr_btn_clicked) else 0x00
                out.append(val)
            else:
                out.append(self.regs[a])
        return True, bytes(out)


class Es8311Device:
    """Emulated Everest ES8311 Mono Audio Codec on I2C 0x18."""

    def __init__(self):
        self.regs = bytearray(256)
        self.cursor = 0
        self.reset()

    def reset(self) -> None:
        self.regs[:] = bytes(256)
        self.regs[0xFD] = 0x83
        self.regs[0xFE] = 0x11
        self.regs[0xFF] = 0x00
        self.cursor = 0

    def xfer(self, write: bytes, read_len: int) -> tuple[bool, bytes]:
        if write:
            reg = write[0]
            for i, b in enumerate(write[1:]):
                addr = (reg + i) & 0xFF
                if addr < 0xFD:
                    self.regs[addr] = b
            self.cursor = reg
            if read_len == 0:
                return True, b""
        out = bytearray()
        for _ in range(read_len):
            a = self.cursor
            self.cursor = (self.cursor + 1) & 0xFF
            out.append(self.regs[a])
        return True, bytes(out)


def encode_nec_ir_pulses(address: int, command: int) -> list[int]:
    """Encode an NEC infrared frame as active-low pulse widths in nanoseconds (VS1838B style)."""
    # NEC: 9ms low leader, 4.5ms high space, 32 bits LSB-first (addr, ~addr, cmd, ~cmd), 562.5us trailer
    widths = [9_000_000, 4_500_000]
    payload = [address & 0xFF, (~address) & 0xFF, command & 0xFF, (~command) & 0xFF]
    for byte in payload:
        for bit in range(8):
            widths.append(562_500)  # burst (low)
            widths.append(1_687_500 if (byte >> bit) & 1 else 562_500)  # space (high)
    widths.append(562_500)  # stop burst (low) -> ends HIGH
    return widths


class M5StickS3Board:
    """Complete M5StickS3 co-simulation session over esp-emu's --cosim-tcp socket."""

    def __init__(
        self,
        on_event: Optional[Callable[[str, dict], None]] = None,
        on_audio: Optional[Callable[[bytes, int, int, int], None]] = None,
    ):
        self.panel = St7789Panel(dc_pin=PIN_LCD_DC, panel_inverted=True)
        self.imu_state = ImuState()
        self.power_state = PowerState()
        self.bmi270 = Bmi270Device(self.imu_state)
        self.m5pm1 = M5Pm1Device(self.power_state, on_power_off=lambda: self._emit("pmic_power_off", {}))
        self.es8311 = Es8311Device()

        self.on_event = on_event
        self.on_audio = on_audio

        self.sock = None
        self._send_lock = threading.Lock()
        self._stop = threading.Event()
        self._thread: Optional[threading.Thread] = None

        self.now_ns = 0
        self.attached = False
        self.backlight_level = True
        self._last_bl_high = time.monotonic()
        self.btn_a_pressed = False
        self.btn_b_pressed = False
        self._btn_down_at: dict[str, float] = {}
        self._btn_release_timers: dict[str, threading.Timer] = {}
        self.i2s_tx_fmt = (22050, 1, 16)  # rate, channels, bits
        self.i2s_rx_fmt: Optional[tuple[int, int, int]] = None
        self._mic_phase = 0.0
        self._mic_thread: Optional[threading.Thread] = None
        self.ir_tx_log: deque[dict] = deque(maxlen=50)
        self.i2c_stats = {"bmi270": 0, "m5pm1": 0, "es8311": 0}
        self.spi_transfers = 0

    def start(self, port: int, host: str = "127.0.0.1") -> None:
        self._stop.clear()
        self._thread = threading.Thread(
            target=self._run_loop, args=(host, port), name="m5sticks3-cosim", daemon=True
        )
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self.sock is not None:
            try:
                self.sock.shutdown(2)
            except OSError:
                pass
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        self.attached = False

    def _emit(self, kind: str, data: dict) -> None:
        if self.on_event:
            try:
                self.on_event(kind, data)
            except Exception:
                pass

    def _send(self, msg: bytes) -> None:
        with self._send_lock:
            if self.sock is not None:
                try:
                    wire.send(self.sock, msg)
                except OSError:
                    pass

    def _drive_btn_now(self, b: str, pressed: bool) -> None:
        if b == "a":
            self.btn_a_pressed = pressed
            # Timestamp 0 applies immediately in esp-emu; active-low (0=pressed, 1=released)
            self._send(wire.gpio_drive(0, PIN_BTN_A, 0 if pressed else 1))
        elif b == "b":
            self.btn_b_pressed = pressed
            self._send(wire.gpio_drive(0, PIN_BTN_B, 0 if pressed else 1))
        elif b == "pwr":
            self.power_state.pwr_btn_pressed = pressed
            if pressed:
                self.power_state.pwr_btn_clicked = True
        self._emit("hardware", self.status_dict())

    def set_button(self, button: str, pressed: bool) -> None:
        """Set virtual button state ('a', 'b', or 'pwr') with a 120ms minimum pulse so quick taps are never missed by firmware polling."""
        b = button.lower()
        if b not in ("a", "b", "pwr"):
            return

        # Cancel any pending delayed release for this button
        prev_timer = self._btn_release_timers.pop(b, None)
        if prev_timer is not None:
            prev_timer.cancel()

        if pressed:
            self._btn_down_at[b] = time.monotonic()
            self._drive_btn_now(b, True)
        else:
            held = time.monotonic() - self._btn_down_at.get(b, 0.0)
            min_hold = 0.12  # 120ms minimum pulse
            if held < min_hold:
                t = threading.Timer(min_hold - held, self._drive_btn_now, args=(b, False))
                t.daemon = True
                self._btn_release_timers[b] = t
                t.start()
            else:
                self._drive_btn_now(b, False)

    def send_ir_nec(self, address: int, command: int) -> None:
        """Inject an NEC infrared frame on GPIO 42 (IR-RX, active-low)."""
        widths = encode_nec_ir_pulses(address, command)
        self._send(wire.pulse_drive(self.now_ns, PIN_IR_RX, 0, widths))
        self._emit("ir_rx", {"protocol": "NEC", "address": f"0x{address:02X}", "command": f"0x{command:02X}"})

    def update_imu(
        self,
        pitch: Optional[float] = None,
        roll: Optional[float] = None,
        yaw: Optional[float] = None,
        shake: bool = False,
        slide_cm: Optional[float] = None,
        temp_c: Optional[float] = None,
    ) -> None:
        now = time.monotonic()
        dt = max(0.02, min(0.25, now - self.imu_state.last_angle_ts)) if self.imu_state.last_angle_ts > 0 else 0.05
        d_roll = (float(roll) - self.imu_state.roll_deg) if roll is not None else 0.0
        d_pitch = (float(pitch) - self.imu_state.pitch_deg) if pitch is not None else 0.0
        d_yaw = (float(yaw) - self.imu_state.yaw_deg) if yaw is not None else 0.0
        if abs(d_roll) > 0.1 or abs(d_pitch) > 0.1 or abs(d_yaw) > 0.1:
            self.imu_state.gyro_x = max(-1500.0, min(1500.0, d_roll / dt))
            self.imu_state.gyro_y = max(-1500.0, min(1500.0, d_pitch / dt))
            self.imu_state.gyro_z = max(-1500.0, min(1500.0, d_yaw / dt))
            self.imu_state.gyro_until = now + 0.18
            self.imu_state.last_angle_ts = now

        if pitch is not None:
            self.imu_state.pitch_deg = float(pitch)
        if roll is not None:
            self.imu_state.roll_deg = float(roll)
        if yaw is not None:
            self.imu_state.yaw_deg = float(yaw)
        if temp_c is not None:
            self.imu_state.temp_c = max(-20.0, min(95.0, float(temp_c)))
        if shake:
            self.imu_state.shake_until = time.monotonic() + 0.65
        if slide_cm is not None and abs(float(slide_cm)) > 0.1:
            cm = float(slide_cm)
            self.imu_state.slide_distance_m = cm / 100.0
            self.imu_state.slide_duration = 1.1 if abs(cm) >= 60.0 else 0.75
            self.imu_state.slide_start = time.monotonic()
        self._emit("hardware", self.status_dict())

    def update_power(self, battery_mv: Optional[int] = None, usb_connected: Optional[bool] = None) -> None:
        if battery_mv is not None:
            self.power_state.battery_mv = int(battery_mv)
        if usb_connected is not None:
            self.power_state.usb_connected = bool(usb_connected)
        self._emit("hardware", self.status_dict())

    @property
    def backlight_on(self) -> bool:
        return self.backlight_level or (time.monotonic() - self._last_bl_high < 0.25)

    def status_dict(self) -> dict:
        return {
            "attached": self.attached,
            "backlight": self.backlight_on,
            "display_on": self.panel.display_on,
            "lcd_power": self.power_state.lcd_power,
            "speaker_enable": self.power_state.speaker_enable,
            "btn_a": self.btn_a_pressed,
            "btn_b": self.btn_b_pressed,
            "btn_pwr": self.power_state.pwr_btn_pressed,
            "battery_mv": self.power_state.battery_mv,
            "usb_connected": self.power_state.usb_connected,
            "imu": {
                "pitch": self.imu_state.pitch_deg,
                "roll": self.imu_state.roll_deg,
                "yaw": self.imu_state.yaw_deg,
                "shaking": time.monotonic() < self.imu_state.shake_until,
                "temp_c": round(self.imu_state.temp_c, 1),
            },
            "stats": {
                "spi_transfers": self.spi_transfers,
                "frame_seq": self.panel.frame_seq,
                "i2c": dict(self.i2c_stats),
            },
        }

    def _run_loop(self, host: str, port: int) -> None:
        # Retry connecting while esp-emu opens --cosim-tcp
        sock = None
        for _ in range(100):
            if self._stop.is_set():
                return
            try:
                sock = wire.socket.create_connection((host, port), timeout=1.0)
                sock.settimeout(None)
                sock.setsockopt(wire.socket.IPPROTO_TCP, wire.socket.TCP_NODELAY, 1)
                break
            except OSError:
                time.sleep(0.05)

        if sock is None:
            self._emit("error", {"message": "Could not connect to esp-emu cosim-tcp port"})
            return

        self.sock = sock

        # Build all hardware claims for the M5StickS3 board
        # Include I2C SDA/SCL (47/48) in drive_mask to model the PCB's external 4.7k pull-ups
        # which M5GFX's auto-detector probes via pulldown_high on boot.
        drive_mask = (
            (1 << PIN_BTN_A)
            | (1 << PIN_BTN_B)
            | (1 << PIN_IR_RX)
            | (1 << PIN_I2C_SDA)
            | (1 << PIN_I2C_SCL)
        )
        watch_mask = (1 << PIN_LCD_BL) | (1 << PIN_LCD_RST)
        edge_mask = 1 << PIN_IR_TX

        claims = [
            wire.gpio_claim(drive_mask, watch_mask, edge_mask),
            wire.spi_claim(PIN_LCD_CS, clk_pin=PIN_LCD_SCLK, mosi_pin=PIN_LCD_MOSI),
            wire.i2c_claim(I2C_ADDR_BMI270, PIN_I2C_SCL, PIN_I2C_SDA),
            wire.i2c_claim(I2C_ADDR_M5PM1, PIN_I2C_SCL, PIN_I2C_SDA),
            wire.i2c_claim(I2C_ADDR_ES8311, PIN_I2C_SCL, PIN_I2C_SDA),
            wire.i2s_claim(dout_pin=PIN_I2S_DOUT, din_pin=PIN_I2S_DIN),
        ]

        self._send(wire.register("m5sticks3-virtual-board", *claims))
        topic, ack = wire.recv(sock)
        ok, reason = wire.accepted(ack)
        if not ok:
            self._emit("error", {"message": f"Cosim registration refused ({topic}): {reason}"})
            self.stop()
            return

        self.attached = True
        # Drive active-low inputs & I2C external pull-ups HIGH from the start
        self._send(wire.gpio_drive(0, PIN_BTN_A, 1))
        self._send(wire.gpio_drive(0, PIN_BTN_B, 1))
        self._send(wire.gpio_drive(0, PIN_IR_RX, 1))
        self._send(wire.gpio_drive(0, PIN_I2C_SDA, 1))
        self._send(wire.gpio_drive(0, PIN_I2C_SCL, 1))
        self._emit("hardware", self.status_dict())

        rx_buf = bytearray()
        try:
            while not self._stop.is_set():
                chunk = sock.recv(65536)
                if not chunk:
                    break
                rx_buf.extend(chunk)
                pos = 0
                blen = len(rx_buf)
                while blen - pos >= 4:
                    frame_len = struct.unpack_from("<I", rx_buf, pos)[0]
                    if blen - pos < 4 + frame_len:
                        break
                    pos += 4
                    if frame_len >= 2:
                        tlen = struct.unpack_from("<H", rx_buf, pos)[0]
                        topic = bytes(rx_buf[pos + 2 : pos + 2 + tlen]).decode()
                        payload = bytes(rx_buf[pos + 2 + tlen : pos + frame_len])
                        self._handle_frame(topic, payload)
                    pos += frame_len
                if pos:
                    del rx_buf[:pos]
        except OSError:
            pass
        finally:
            self.attached = False
            self._emit("hardware", self.status_dict())

    def _mic_feeder_loop(self) -> None:
        """Feed virtual MEMS microphone PCM samples into esp-emu I2S RX."""
        while not self._stop.is_set() and self.attached:
            fmt = self.i2s_rx_fmt
            if not fmt:
                time.sleep(0.05)
                continue
            rate, channels, bits = fmt
            if bits != 16:
                time.sleep(0.05)
                continue
            # 20ms chunk of warm speech-like dual-tone test signal when BtnA is held, else quiet room noise
            frames = max(64, rate // 50)
            samples = bytearray(frames * channels * 2)
            active = self.btn_a_pressed
            phase = self._mic_phase
            step1 = 2.0 * math.pi * 440.0 / rate
            step2 = 2.0 * math.pi * 660.0 / rate
            off = 0
            for i in range(frames):
                if active:
                    env = 0.65 + 0.35 * math.sin(phase * 0.015)
                    val = int(11000 * env * (0.65 * math.sin(phase) + 0.35 * math.sin(phase * 1.5)))
                else:
                    val = int(180 * math.sin(phase * 0.5))
                phase += step1
                for _ in range(channels):
                    struct.pack_into("<h", samples, off, val)
                    off += 2
            self._mic_phase = phase % (2.0 * math.pi * 1000.0)
            self._send(wire.i2s_in(bytes(samples)))
            time.sleep(0.02)

    def _handle_frame(self, topic: str, payload: bytes) -> None:
        msg = wire.decode(payload)
        if wire.SIM_TIME in msg:
            self.now_ns = msg[wire.SIM_TIME]

        if topic == "SIM/RESET":
            self.panel.reset()
            self.bmi270.reset()
            self.m5pm1.reset()
            self.es8311.reset()
            self._send(wire.gpio_drive(0, PIN_BTN_A, 0 if self.btn_a_pressed else 1))
            self._send(wire.gpio_drive(0, PIN_BTN_B, 0 if self.btn_b_pressed else 1))
            self._send(wire.gpio_drive(0, PIN_IR_RX, 1))
            self._send(wire.gpio_drive(0, PIN_I2C_SDA, 1))
            self._send(wire.gpio_drive(0, PIN_I2C_SCL, 1))
            self._emit("reset", {})
            return

        # GPIO watch updates
        gl = wire.gpio_level(msg)
        if gl is not None:
            pin, level = gl
            if pin == PIN_LCD_BL:
                if level:
                    self._last_bl_high = time.monotonic()
                self.backlight_level = level
            elif pin == PIN_LCD_RST and not level:
                self.panel.reset()

        # IR TX edge capture
        ge = wire.gpio_edges(msg)
        if ge is not None:
            pin, first_level, widths_ns, at_ns = ge
            if pin == PIN_IR_TX and widths_ns:
                entry = {
                    "time_ms": round(at_ns / 1_000_000, 2),
                    "edges": len(widths_ns),
                    "total_us": round(sum(widths_ns) / 1000, 1),
                    "first_level": int(first_level),
                }
                self.ir_tx_log.append(entry)
                self._emit("ir_tx", entry)

        # I2S Audio format & samples
        ifmt = wire.i2s_format(msg)
        if ifmt is not None:
            receive, rate, channels, bits = ifmt
            if receive and rate > 0:
                self.i2s_rx_fmt = (rate, max(channels, 1), max(bits, 16))
                if self._mic_thread is None or not self._mic_thread.is_alive():
                    self._mic_thread = threading.Thread(
                        target=self._mic_feeder_loop, name="m5sticks3-mic", daemon=True
                    )
                    self._mic_thread.start()
            elif not receive and rate > 0:
                self.i2s_tx_fmt = (rate, max(channels, 1), max(bits, 16))
        pcm = wire.i2s_out(msg)
        if pcm and self.on_audio:
            rate, ch, bits = self.i2s_tx_fmt
            self.on_audio(pcm, rate, ch, bits)

        # I2C Bus Requests
        ireq = wire.i2c_request(msg)
        if ireq is not None:
            cid, t = ireq
            if t.addr == I2C_ADDR_BMI270:
                self.i2c_stats["bmi270"] += 1
                ack, data = self.bmi270.xfer(t.write, t.read_len)
            elif t.addr == I2C_ADDR_M5PM1:
                self.i2c_stats["m5pm1"] += 1
                ack, data = self.m5pm1.xfer(t.write, t.read_len)
            elif t.addr == I2C_ADDR_ES8311:
                self.i2c_stats["es8311"] += 1
                ack, data = self.es8311.xfer(t.write, t.read_len)
            else:
                ack, data = False, b""
            self._send(wire.i2c_reply(cid, data, ack))
            return

        # SPI Bus Requests (ST7789 Display)
        sreq = wire.spi_request(msg)
        if sreq is not None:
            cid, t = sreq
            self.spi_transfers += 1
            data = self.panel.transfer(t)
            rx_len = t.get(4, 0)
            if rx_len:
                self._send(wire.bus_reply(cid, data if data is not None else bytes(rx_len)))
