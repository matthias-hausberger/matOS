import React, { useEffect, useState } from "react";
import {
  Activity,
  BatteryCharging,
  Bluetooth,
  BluetoothOff,
  CheckCircle2,
  Cpu,
  Globe,
  Radio,
  RotateCcw,
  Save,
  Sparkles,
  Thermometer,
  Wifi,
  WifiOff,
} from "lucide-react";
import { EmulatorStatus, HardwareState, IrEvent } from "../types";

interface Props {
  viewMode: "flat" | "3d";
  status: EmulatorStatus | null;
  hardware: HardwareState | null;
  irLog: IrEvent[];
  onWifiChange: (ssid: string, password: string) => void;
  onImuChange: (patch: { pitch?: number; roll?: number; yaw?: number; shake?: boolean; slide_cm?: number; temp_c?: number }) => void;
  onPowerChange: (patch: { battery_mv?: number; usb_connected?: boolean }) => void;
  onConnectivityChange: (patch: { wifi_enabled?: boolean; ble_enabled?: boolean }) => void;
  onSendIrNec: (address: number, command: number, label: string) => void;
}

const IMU_PRESETS = [
  { label: "Front", pitch: 0, roll: 0, yaw: 0 },
  { label: "Side L (-90°)", pitch: 0, roll: -90, yaw: 0 },
  { label: "Side R (90°)", pitch: 0, roll: 90, yaw: 0 },
  { label: "Flat", pitch: 90, roll: 0, yaw: 0 },
  { label: "Upside Down", pitch: 180, roll: 0, yaw: 0 },
];

const IR_BUTTONS = [
  { label: "PWR", addr: 0x00, cmd: 0x45 },
  { label: "UP", addr: 0x00, cmd: 0x18 },
  { label: "DOWN", addr: 0x00, cmd: 0x52 },
  { label: "OK", addr: 0x00, cmd: 0x1c },
  { label: "VOL+", addr: 0x00, cmd: 0x46 },
  { label: "VOL-", addr: 0x00, cmd: 0x15 },
];

export const HardwarePanel: React.FC<Props> = ({
  viewMode,
  status,
  hardware,
  irLog,
  onWifiChange,
  onImuChange,
  onPowerChange,
  onConnectivityChange,
  onSendIrNec,
}) => {
  const [panelTab, setPanelTab] = useState<"hardware" | "environment">("hardware");
  const [envText, setEnvText] = useState("");
  const [envError, setEnvError] = useState<string | null>(null);
  const [envFeedback, setEnvFeedback] = useState<{ ok: boolean; msg: string } | null>(null);
  const [savingEnv, setSavingEnv] = useState(false);

  useEffect(() => {
    fetch("/api/config/emulator-env")
      .then((r) => (r.ok ? r.json() : null))
      .then((data) => {
        if (data?.config) {
          setEnvText(JSON.stringify(data.config, null, 2));
          if (data.config.wifi?.ssid) {
            onWifiChange(data.config.wifi.ssid, data.config.wifi.password ?? "");
          }
        }
      })
      .catch(() => {});
  }, []);

  const handleEnvChange = (val: string) => {
    setEnvText(val);
    setEnvFeedback(null);
    try {
      JSON.parse(val);
      setEnvError(null);
    } catch (e) {
      setEnvError((e as Error).message);
    }
  };

  const handleFormatEnv = () => {
    try {
      const parsed = JSON.parse(envText);
      setEnvText(JSON.stringify(parsed, null, 2));
      setEnvError(null);
    } catch (e) {
      setEnvError((e as Error).message);
    }
  };

  const handleSaveEnv = async () => {
    setSavingEnv(true);
    setEnvFeedback(null);
    try {
      const parsed = JSON.parse(envText);
      const r = await fetch("/api/config/emulator-env", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ config: parsed }),
      });
      const data = await r.json();
      if (!r.ok) throw new Error(data.detail || "Failed to save");
      setEnvText(JSON.stringify(data.config, null, 2));
      if (data.config?.wifi?.ssid) {
        onWifiChange(data.config.wifi.ssid, data.config.wifi.password ?? "");
      }
      setEnvError(null);
      setEnvFeedback({
        ok: true,
        msg: "Simulator environment saved (takes effect on next boot / reset).",
      });
    } catch (e) {
      setEnvFeedback({ ok: false, msg: String(e) });
    } finally {
      setSavingEnv(false);
    }
  };

  const pitch = hardware?.imu.pitch ?? 0;
  const roll = hardware?.imu.roll ?? 0;
  const yaw = hardware?.imu.yaw ?? 0;
  const batteryMv = hardware?.battery_mv ?? 4120;
  const batteryPct = Math.max(0, Math.min(100, Math.round(((batteryMv - 3300) / 900) * 100)));
  const usbConnected = hardware?.usb_connected ?? true;
  const running = status?.running ?? false;
  const wifiSimOn = status?.connectivity?.wifi_enabled ?? true;
  const bleSimOn = status?.connectivity?.ble_enabled ?? true;

  return (
    <aside className="w-80 shrink-0 border-l border-border-subtle bg-surface flex flex-col h-full overflow-hidden">
      {/* Segmented Switch: Hardware vs Environment */}
      <div className="px-3 py-2.5 border-b border-border-subtle flex items-center justify-between gap-2 bg-surface-2/40">
        <div className="inline-flex flex-1 rounded-xl bg-surface-2 border border-border-subtle p-0.5">
          <button
            type="button"
            onClick={() => setPanelTab("hardware")}
            className={`flex-1 inline-flex items-center justify-center gap-1.5 py-1 rounded-lg text-[11px] font-semibold transition-colors cursor-pointer ${
              panelTab === "hardware"
                ? "bg-orange-500 text-white shadow-xs"
                : "text-fg-muted hover:text-fg"
            }`}
          >
            <Cpu className="w-3 h-3" />
            Hardware
          </button>
          <button
            type="button"
            onClick={() => setPanelTab("environment")}
            className={`flex-1 inline-flex items-center justify-center gap-1.5 py-1 rounded-lg text-[11px] font-semibold transition-colors cursor-pointer ${
              panelTab === "environment"
                ? "bg-sky-500 text-white shadow-xs"
                : "text-fg-muted hover:text-fg"
            }`}
          >
            <Globe className="w-3 h-3" />
            Environment
          </button>
        </div>

        <span
          className={`text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full border shrink-0 ${
            hardware?.attached
              ? "bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
              : "bg-surface-2 text-fg-muted border-border-subtle"
          }`}
        >
          {hardware?.attached ? "CoSim" : "Off"}
        </span>
      </div>

      {panelTab === "hardware" ? (
        <div className="flex-1 overflow-y-auto p-3.5 space-y-3.5">
          {/* BMI270 6-Axis IMU (Pitch/Roll/Yaw only in 3D Mode!) */}
          {viewMode === "3d" ? (
            <section className="rounded-xl border border-border-subtle bg-surface-2/55 p-3 space-y-2.5">
              <div className="flex items-center justify-between">
                <div className="flex items-center gap-1.5 text-xs font-semibold text-fg">
                  <Activity className="w-3.5 h-3.5 text-orange-500" />
                  BMI270 IMU (0x68)
                </div>
                <div className="flex items-center gap-1">
                  <button
                    type="button"
                    disabled={!running}
                    onClick={() => onImuChange({ pitch: 0, roll: 0, yaw: 0 })}
                    className="inline-flex items-center gap-1 px-1.5 py-0.5 rounded-md text-[10px] font-semibold bg-surface text-fg-secondary border border-border hover:bg-surface-3 disabled:opacity-40 cursor-pointer"
                    title="Reset to Front view"
                  >
                    <RotateCcw className="w-2.5 h-2.5" />
                    Front
                  </button>
                  <button
                    type="button"
                    disabled={!running}
                    onClick={() => onImuChange({ shake: true })}
                    className="inline-flex items-center gap-1 px-2 py-0.5 rounded-md text-[10px] font-semibold bg-orange-500/12 text-orange-700 dark:text-orange-300 border border-orange-500/30 hover:bg-orange-500/20 disabled:opacity-40 cursor-pointer"
                    title="Shortcut: X"
                  >
                    <Sparkles className="w-3 h-3" />
                    Shake
                  </button>
                </div>
              </div>

              <div className="space-y-2">
                {[
                  { name: "Pitch", key: "pitch" as const, val: pitch },
                  { name: "Roll", key: "roll" as const, val: roll },
                  { name: "Yaw", key: "yaw" as const, val: yaw },
                ].map((axis) => (
                  <div key={axis.key} className="space-y-0.5">
                    <div className="flex justify-between text-[11px] font-mono">
                      <span className="text-fg-muted">{axis.name}</span>
                      <span className="text-fg">{Math.round(axis.val)}°</span>
                    </div>
                    <input
                      type="range"
                      min={-180}
                      max={180}
                      value={axis.val}
                      disabled={!running}
                      onChange={(e) => onImuChange({ [axis.key]: Number(e.target.value) })}
                      className="w-full accent-orange-500 h-1.5 bg-surface-3 rounded-lg cursor-pointer disabled:opacity-40"
                    />
                  </div>
                ))}
              </div>

              <div className="flex flex-wrap gap-1 pt-1">
                {IMU_PRESETS.map((p) => (
                  <button
                    key={p.label}
                    type="button"
                    disabled={!running}
                    onClick={() => onImuChange({ pitch: p.pitch, roll: p.roll, yaw: p.yaw })}
                    className="px-2 py-0.5 rounded-md text-[10px] font-mono bg-surface hover:bg-surface-3 text-fg-secondary border border-border-subtle disabled:opacity-40 cursor-pointer"
                  >
                    {p.label}
                  </button>
                ))}
              </div>

              <div className="space-y-1 pt-1 border-t border-border-subtle">
                <div className="text-[10px] text-fg-muted">Ruler Slide Test (Y Axis)</div>
                <div className="grid grid-cols-3 gap-1.5">
                  {[
                    { label: "-25 cm", cm: -25 },
                    { label: "+25 cm", cm: 25 },
                    { label: "+100 cm", cm: 100 },
                  ].map((s) => (
                    <button
                      key={s.label}
                      type="button"
                      disabled={!running}
                      onClick={() => onImuChange({ slide_cm: s.cm })}
                      className="py-1 rounded-lg text-[10px] font-mono font-semibold bg-surface hover:bg-orange-500/15 hover:text-orange-700 dark:hover:text-orange-200 hover:border-orange-500/40 text-fg-secondary border border-border-subtle disabled:opacity-40 transition-colors cursor-pointer"
                    >
                      {s.label}
                    </button>
                  ))}
                </div>
              </div>
            </section>
          ) : (
            <section className="rounded-xl border border-border-subtle bg-surface-2/55 p-3 space-y-2.5">
              <div className="flex items-center justify-between">
                <div className="flex items-center gap-1.5 text-xs font-semibold text-fg">
                  <Activity className="w-3.5 h-3.5 text-orange-500" />
                  BMI270 Motion
                </div>
                <button
                  type="button"
                  disabled={!running}
                  onClick={() => onImuChange({ shake: true })}
                  className="inline-flex items-center gap-1 px-2 py-0.5 rounded-md text-[10px] font-semibold bg-orange-500/12 text-orange-700 dark:text-orange-300 border border-orange-500/30 hover:bg-orange-500/20 disabled:opacity-40 cursor-pointer"
                  title="Shortcut: X"
                >
                  <Sparkles className="w-3 h-3" />
                  Shake (X)
                </button>
              </div>
              <div className="space-y-1">
                <div className="text-[10px] text-fg-muted">Ruler Slide Test (Y Axis)</div>
                <div className="grid grid-cols-3 gap-1.5">
                  {[
                    { label: "-25 cm", cm: -25 },
                    { label: "+25 cm", cm: 25 },
                    { label: "+100 cm", cm: 100 },
                  ].map((s) => (
                    <button
                      key={s.label}
                      type="button"
                      disabled={!running}
                      onClick={() => onImuChange({ slide_cm: s.cm })}
                      className="py-1 rounded-lg text-[10px] font-mono font-semibold bg-surface hover:bg-orange-500/15 hover:text-orange-700 dark:hover:text-orange-200 hover:border-orange-500/40 text-fg-secondary border border-border-subtle disabled:opacity-40 transition-colors cursor-pointer"
                    >
                      {s.label}
                    </button>
                  ))}
                </div>
              </div>
            </section>
          )}

          {/* Connectivity Simulation (Wi-Fi / Bluetooth Offline Test) */}
          <section className="rounded-xl border border-border-subtle bg-surface-2/55 p-3 space-y-2">
            <div className="text-xs font-semibold text-fg">
              Radio Simulation (Offline Test)
            </div>
            <div className="grid grid-cols-2 gap-2">
              <button
                type="button"
                onClick={() => onConnectivityChange({ wifi_enabled: !wifiSimOn })}
                className={`flex items-center justify-center gap-1.5 py-2 px-2 rounded-lg text-[11px] font-semibold border transition-colors cursor-pointer ${
                  wifiSimOn
                    ? "bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border-emerald-500/35 hover:bg-emerald-500/20"
                    : "bg-rose-500/12 text-rose-700 dark:text-rose-300 border-rose-500/35 hover:bg-rose-500/20"
                }`}
                title="Simulate Wi-Fi available / offline"
              >
                {wifiSimOn ? <Wifi className="w-3.5 h-3.5" /> : <WifiOff className="w-3.5 h-3.5" />}
                {wifiSimOn ? "Wi-Fi ON" : "Wi-Fi OFF"}
              </button>
              <button
                type="button"
                onClick={() => onConnectivityChange({ ble_enabled: !bleSimOn })}
                className={`flex items-center justify-center gap-1.5 py-2 px-2 rounded-lg text-[11px] font-semibold border transition-colors cursor-pointer ${
                  bleSimOn
                    ? "bg-sky-500/12 text-sky-700 dark:text-sky-300 border-sky-500/35 hover:bg-sky-500/20"
                    : "bg-rose-500/12 text-rose-700 dark:text-rose-300 border-rose-500/35 hover:bg-rose-500/20"
                }`}
                title="Simulate Bluetooth available / disabled"
              >
                {bleSimOn ? <Bluetooth className="w-3.5 h-3.5" /> : <BluetoothOff className="w-3.5 h-3.5" />}
                {bleSimOn ? "BLE ON" : "BLE OFF"}
              </button>
            </div>
          </section>

          {/* Thermal Sensor Simulation (BMI270 PCB / Overheat Protection Test) */}
          <section className="rounded-xl border border-border-subtle bg-surface-2/55 p-3 space-y-2">
            {(() => {
              const tempC = hardware?.imu.temp_c ?? 28;
              const isCrit = tempC >= 60;
              const isWarn = tempC >= 50;
              return (
                <>
                  <div className="flex items-center justify-between">
                    <div className="flex items-center gap-1.5 text-xs font-semibold text-fg">
                      <Thermometer
                        className={`w-3.5 h-3.5 ${
                          isCrit ? "text-rose-500" : isWarn ? "text-amber-500" : "text-emerald-500"
                        }`}
                      />
                      Temperature (BMI270)
                    </div>
                    <span
                      className={`text-[11px] font-mono font-bold ${
                        isCrit
                          ? "text-rose-600 dark:text-rose-400"
                          : isWarn
                          ? "text-amber-600 dark:text-amber-400"
                          : "text-emerald-600 dark:text-emerald-400"
                      }`}
                    >
                      {tempC.toFixed(1)} °C
                    </span>
                  </div>
                  <input
                    type="range"
                    min={20}
                    max={80}
                    step={0.5}
                    value={tempC}
                    disabled={!running}
                    onChange={(e) => onImuChange({ temp_c: Number(e.target.value) })}
                    className={`w-full h-1.5 bg-surface-3 rounded-lg cursor-pointer disabled:opacity-40 ${
                      isCrit ? "accent-rose-500" : isWarn ? "accent-amber-500" : "accent-emerald-500"
                    }`}
                  />
                  <div className="grid grid-cols-3 gap-1.5">
                    {[
                      { label: "28°C OK", val: 28, cls: "hover:border-emerald-500/40 hover:text-emerald-600 dark:hover:text-emerald-300" },
                      { label: "54°C Warn", val: 54, cls: "hover:border-amber-500/40 hover:text-amber-600 dark:hover:text-amber-300" },
                      { label: "64°C Crit", val: 64, cls: "hover:border-rose-500/40 hover:text-rose-600 dark:hover:text-rose-300" },
                    ].map((p) => (
                      <button
                        key={p.label}
                        type="button"
                        disabled={!running}
                        onClick={() => onImuChange({ temp_c: p.val })}
                        className={`py-1 rounded-lg text-[10px] font-mono font-semibold bg-surface text-fg-secondary border border-border-subtle disabled:opacity-40 transition-colors cursor-pointer ${p.cls}`}
                      >
                        {p.label}
                      </button>
                    ))}
                  </div>
                </>
              );
            })()}
          </section>

          {/* M5PM1 Power Management */}
          <section className="rounded-xl border border-border-subtle bg-surface-2/55 p-3 space-y-2.5">
            <div className="flex items-center justify-between">
              <div className="flex items-center gap-1.5 text-xs font-semibold text-fg">
                <BatteryCharging className="w-3.5 h-3.5 text-emerald-500" />
                M5PM1 Power (0x6E)
              </div>
              <span className="text-[11px] font-mono font-semibold text-emerald-600 dark:text-emerald-400">
                {(batteryMv / 1000).toFixed(2)}V ({batteryPct}%)
              </span>
            </div>

            <input
              type="range"
              min={3300}
              max={4200}
              step={10}
              value={batteryMv}
              disabled={!running}
              onChange={(e) => onPowerChange({ battery_mv: Number(e.target.value) })}
              className="w-full accent-emerald-500 h-1.5 bg-surface-3 rounded-lg cursor-pointer disabled:opacity-40"
            />

            <div className="flex items-center justify-between text-xs pt-0.5">
              <label className="flex items-center gap-2 text-fg-secondary cursor-pointer">
                <input
                  type="checkbox"
                  checked={usbConnected}
                  disabled={!running}
                  onChange={(e) => onPowerChange({ usb_connected: e.target.checked })}
                  className="accent-orange-500 rounded"
                />
                USB-C 5V
              </label>
              <div className="flex gap-1.5 text-[10px] font-mono">
                <span
                  className={`px-1.5 py-0.5 rounded ${
                    hardware?.lcd_power
                      ? "bg-emerald-500/15 text-emerald-700 dark:text-emerald-300"
                      : "bg-surface text-fg-faint border border-border-subtle"
                  }`}
                >
                  LCD
                </span>
                <span
                  className={`px-1.5 py-0.5 rounded ${
                    hardware?.speaker_enable
                      ? "bg-amber-500/15 text-amber-700 dark:text-amber-300"
                      : "bg-surface text-fg-faint border border-border-subtle"
                  }`}
                >
                  AMP
                </span>
              </div>
            </div>
          </section>

          {/* Infrared Remote & Log */}
          <section className="rounded-xl border border-border-subtle bg-surface-2/55 p-3 space-y-2">
            <div className="flex items-center gap-1.5 text-xs font-semibold text-fg">
              <Radio className="w-3.5 h-3.5 text-rose-500" />
              Infrared (TX G46 / RX G42)
            </div>

            <div className="grid grid-cols-3 gap-1.5">
              {IR_BUTTONS.map((btn) => (
                <button
                  key={btn.label}
                  type="button"
                  disabled={!running}
                  onClick={() => onSendIrNec(btn.addr, btn.cmd, btn.label)}
                  className="py-1 rounded-lg text-[10px] font-mono font-semibold bg-surface hover:bg-rose-500/15 hover:text-rose-700 dark:hover:text-rose-200 hover:border-rose-500/40 text-fg-secondary border border-border-subtle disabled:opacity-40 transition-colors cursor-pointer"
                >
                  {btn.label}
                </button>
              ))}
            </div>

            {irLog.length > 0 && (
              <div className="mt-1 max-h-20 overflow-y-auto rounded-lg bg-terminal border border-border-subtle p-1.5 font-mono text-[10px] space-y-0.5">
                {irLog.slice(-6).map((ev, i) => (
                  <div
                    key={i}
                    className={
                      ev.dir === "tx"
                        ? "text-rose-600 dark:text-rose-300"
                        : "text-sky-600 dark:text-sky-300"
                    }
                  >
                    [{ev.dir.toUpperCase()}] {ev.detail}
                  </div>
                ))}
              </div>
            )}
          </section>

          {/* Bus Telemetry */}
          <section className="rounded-xl border border-border-subtle bg-surface-2/40 p-2.5 text-[10px] font-mono text-fg-muted space-y-1">
            <div className="flex justify-between">
              <span>SPI LCD Transfers</span>
              <span className="text-fg">{hardware?.stats.spi_transfers ?? 0}</span>
            </div>
            <div className="flex justify-between">
              <span>I2C M5PM1 / BMI270 / ES8311</span>
              <span className="text-fg">
                {hardware?.stats.i2c.m5pm1 ?? 0} / {hardware?.stats.i2c.bmi270 ?? 0} /{" "}
                {hardware?.stats.i2c.es8311 ?? 0}
              </span>
            </div>
          </section>
        </div>
      ) : (
        /* ENVIRONMENT TAB: Multi-line Config-JSON for the Simulator */
        <div className="flex-1 flex flex-col overflow-hidden p-3.5 gap-2.5">
          <div className="space-y-1">
            <div className="flex items-center justify-between">
              <span className="text-xs font-semibold text-sky-600 dark:text-sky-300">
                Simulator Config JSON
              </span>
              <button
                type="button"
                onClick={handleFormatEnv}
                className="text-[10px] font-mono text-fg-muted hover:text-fg cursor-pointer"
              >
                Format
              </button>
            </div>
            <p className="text-[10px] text-fg-muted leading-snug">
              Environment used by the simulator (virtual Wi-Fi SoftAP, Companion host &amp; Clockify). Stored locally (gitignored).
            </p>
          </div>

          <textarea
            value={envText}
            onChange={(e) => handleEnvChange(e.target.value)}
            spellCheck={false}
            className={`flex-1 w-full rounded-xl bg-input border p-2.5 font-mono text-[11px] leading-relaxed text-fg focus:outline-none resize-none ${
              envError
                ? "border-rose-500/70 focus:border-rose-500"
                : "border-border focus:border-sky-500"
            }`}
          />

          {envError && (
            <div className="text-[10px] font-mono text-rose-600 dark:text-rose-400 truncate" title={envError}>
              JSON error: {envError}
            </div>
          )}

          <button
            type="button"
            disabled={savingEnv || Boolean(envError)}
            onClick={handleSaveEnv}
            className="w-full inline-flex items-center justify-center gap-1.5 py-2 rounded-xl text-xs font-bold bg-sky-500 hover:bg-sky-600 dark:hover:bg-sky-400 text-white disabled:opacity-40 transition-colors cursor-pointer"
          >
            <Save className="w-3.5 h-3.5" />
            {savingEnv ? "Saving..." : "Save Environment"}
          </button>

          {envFeedback && (
            <div
              className={`rounded-lg px-2.5 py-1.5 text-[10px] flex items-center gap-1.5 border ${
                envFeedback.ok
                  ? "bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                  : "bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30"
              }`}
            >
              {envFeedback.ok && <CheckCircle2 className="w-3 h-3 shrink-0" />}
              <span>{envFeedback.msg}</span>
            </div>
          )}
        </div>
      )}
    </aside>
  );
};
