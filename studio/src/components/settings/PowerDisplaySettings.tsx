import React from "react";
import {
  AlertTriangle,
  Battery,
  BatteryCharging,
  Clock,
  MonitorOff,
  Power,
  ShieldCheck,
  Sparkles,
  Sun,
} from "lucide-react";
import { DeviceConfigApi } from "./useDeviceConfig";
import { DurationPicker, DurationPreset, ToggleRow } from "./controls";
import { formatDuration } from "./types";

const BAT_DISPLAY_PRESETS: DurationPreset[] = [
  { label: "30s", seconds: 30 },
  { label: "1m", seconds: 60 },
  { label: "2m", seconds: 120 },
  { label: "5m", seconds: 300 },
  { label: "10m", seconds: 600 },
  { label: "Never", seconds: 0 },
];

const BAT_AUTOOFF_PRESETS: DurationPreset[] = [
  { label: "2m", seconds: 120 },
  { label: "5m", seconds: 300 },
  { label: "15m", seconds: 900 },
  { label: "30m", seconds: 1800 },
  { label: "1h", seconds: 3600 },
  { label: "Never", seconds: 0 },
];

const USB_DISPLAY_PRESETS: DurationPreset[] = [
  { label: "1m", seconds: 60 },
  { label: "2m", seconds: 120 },
  { label: "5m", seconds: 300 },
  { label: "15m", seconds: 900 },
  { label: "30m", seconds: 1800 },
  { label: "Never", seconds: 0 },
];

const USB_AUTOOFF_PRESETS: DurationPreset[] = [
  { label: "15m", seconds: 900 },
  { label: "30m", seconds: 1800 },
  { label: "1h", seconds: 3600 },
  { label: "2h", seconds: 7200 },
  { label: "Never", seconds: 0 },
];

const CHARGE_LIMIT_OPTIONS: { pct: number; label: string; sub: string }[] = [
  { pct: 60, label: "60%", sub: "Desk / Storage" },
  { pct: 80, label: "80%", sub: "Balanced Care" },
  { pct: 100, label: "100%", sub: "Full Charge" },
];

const BRIGHTNESS_PRESETS = [20, 40, 60, 80, 100];

interface Props {
  dc: DeviceConfigApi;
  isPluggedIn: boolean | null;
  batteryPct: number | null;
  onJumpToClockify?: () => void;
}

const ProfileSummary: React.FC<{ displayOff: number; autoOff: number; accent: "emerald" | "sky" }> = ({
  displayOff,
  autoOff,
  accent,
}) => {
  const autoBeforeDisplay = autoOff > 0 && displayOff > 0 && autoOff <= displayOff;
  if (autoBeforeDisplay) {
    return (
      <div className="rounded-xl bg-amber-500/12 border border-amber-500/35 px-2.5 py-1.5 text-[11px] text-amber-800 dark:text-amber-200 flex items-center gap-1.5">
        <AlertTriangle className="w-3.5 h-3.5 shrink-0 text-amber-500" />
        <span>
          Power-Off ({formatDuration(autoOff)}) triggers before Display Off ({formatDuration(displayOff)}).
        </span>
      </div>
    );
  }

  const badgeCls =
    accent === "emerald"
      ? "bg-emerald-500/10 border-emerald-500/25 text-emerald-800 dark:text-emerald-200"
      : "bg-sky-500/10 border-sky-500/25 text-sky-800 dark:text-sky-200";

  return (
    <div className={`rounded-xl border px-2.5 py-1.5 text-[11px] font-mono flex flex-wrap items-center gap-x-2 gap-y-0.5 ${badgeCls}`}>
      <span className="inline-flex items-center gap-1">
        <MonitorOff className="w-3 h-3 opacity-80" />
        {displayOff > 0 ? `Display off @ ${formatDuration(displayOff)}` : "Display stays on"}
      </span>
      <span className="opacity-45">→</span>
      <span className="inline-flex items-center gap-1">
        <Power className="w-3 h-3 opacity-80" />
        {autoOff > 0 ? `Power off @ ${formatDuration(autoOff)}` : "Stays powered on"}
      </span>
    </div>
  );
};

export const PowerDisplaySettings: React.FC<Props> = ({ dc, isPluggedIn, batteryPct }) => {
  const cfg = dc.cfg!;
  const update = dc.update;

  const dispBat = cfg.display_off_bat_s ?? 60;
  const offBat = cfg.auto_off_bat_s ?? 300;
  const dispUsb = cfg.display_off_usb_s ?? 300;
  const offUsb = cfg.auto_off_usb_s ?? 0;
  const chargeLimit = cfg.charge_limit_pct ?? 100;
  const brightnessPct = cfg.display_brightness_pct ?? 80;

  return (
    <div className="space-y-4">
      <div>
        <h4 className="text-xs font-bold uppercase tracking-wider text-fg-muted">
          Power Profiles — Battery vs. Plugged In
        </h4>
        <p className="text-xs text-fg-muted mt-0.5">
          Set separate Display Off and full Auto Power-Off timers depending on whether the stick runs on battery or is
          connected to USB-C power.
        </p>
      </div>

      {/* Side-by-side Power Profile Cards */}
      <div className="grid grid-cols-1 xl:grid-cols-2 gap-3.5">
        {/* On Battery Profile */}
        <div
          className={`rounded-2xl border p-4 space-y-4 transition-all ${
            isPluggedIn === false
              ? "bg-gradient-to-b from-emerald-500/10 via-surface-2/50 to-surface-2/50 border-emerald-500/45 shadow-sm"
              : "bg-surface-2/55 border-border-subtle"
          }`}
        >
          <div className="flex items-start justify-between gap-2 pb-2.5 border-b border-border-subtle">
            <div className="flex items-center gap-2.5">
              <div className="w-8 h-8 rounded-xl bg-emerald-500/15 border border-emerald-500/30 flex items-center justify-center text-emerald-600 dark:text-emerald-400 shrink-0">
                <Battery className="w-4 h-4" />
              </div>
              <div>
                <div className="text-xs font-bold text-fg flex items-center gap-2">
                  On Battery
                  {isPluggedIn === false && (
                    <span className="inline-flex items-center gap-1 text-[9px] font-mono font-bold px-1.5 py-0.5 rounded-full bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/35">
                      <span className="w-1.5 h-1.5 rounded-full bg-emerald-500 animate-pulse" />
                      Active now{batteryPct !== null ? ` · ${batteryPct}%` : ""}
                    </span>
                  )}
                </div>
                <div className="text-[11px] text-fg-muted">Unplugged portable mode</div>
              </div>
            </div>
          </div>

          <DurationPicker
            label="Display Off"
            hint="Turns off LCD, pauses Wi-Fi & IMU (press any button to wake)"
            value={dispBat}
            presets={BAT_DISPLAY_PRESETS}
            accent="amber"
            onChange={(s) => update({ display_off_bat_s: s })}
          />

          <div className="border-t border-border-subtle pt-3">
            <DurationPicker
              label="Auto Power-Off"
              hint="Full shutdown after no button presses"
              value={offBat}
              presets={BAT_AUTOOFF_PRESETS}
              accent="rose"
              onChange={(s) => update({ auto_off_bat_s: s })}
            />
          </div>

          <ProfileSummary displayOff={dispBat} autoOff={offBat} accent="emerald" />
        </div>

        {/* Plugged In (USB-C) Profile */}
        <div
          className={`rounded-2xl border p-4 space-y-4 transition-all ${
            isPluggedIn === true
              ? "bg-gradient-to-b from-sky-500/10 via-surface-2/50 to-surface-2/50 border-sky-500/45 shadow-sm"
              : "bg-surface-2/55 border-border-subtle"
          }`}
        >
          <div className="flex items-start justify-between gap-2 pb-2.5 border-b border-border-subtle">
            <div className="flex items-center gap-2.5">
              <div className="w-8 h-8 rounded-xl bg-sky-500/15 border border-sky-500/30 flex items-center justify-center text-sky-600 dark:text-sky-400 shrink-0">
                <BatteryCharging className="w-4 h-4" />
              </div>
              <div>
                <div className="text-xs font-bold text-fg flex items-center gap-2">
                  Plugged In (USB-C)
                  {isPluggedIn === true && (
                    <span className="inline-flex items-center gap-1 text-[9px] font-mono font-bold px-1.5 py-0.5 rounded-full bg-sky-500/15 text-sky-700 dark:text-sky-300 border border-sky-500/35">
                      <span className="w-1.5 h-1.5 rounded-full bg-sky-500 animate-pulse" />
                      Active now{batteryPct !== null ? ` · ${batteryPct}%` : ""}
                    </span>
                  )}
                </div>
                <div className="text-[11px] text-fg-muted">Charging or powered via USB-C</div>
              </div>
            </div>
          </div>

          <DurationPicker
            label="Display Off"
            hint="Screen timeout while connected to USB-C power"
            value={dispUsb}
            presets={USB_DISPLAY_PRESETS}
            accent="sky"
            onChange={(s) => update({ display_off_usb_s: s })}
          />

          <div className="border-t border-border-subtle pt-3">
            <DurationPicker
              label="Auto Power-Off"
              hint="Deep-sleep / power-off after idle on USB-C (wake via M5 button)"
              value={offUsb}
              presets={USB_AUTOOFF_PRESETS}
              accent="sky"
              onChange={(s) => update({ auto_off_usb_s: s })}
            />
          </div>

          <ProfileSummary displayOff={dispUsb} autoOff={offUsb} accent="sky" />
        </div>
      </div>

      {/* Bottom Row: Battery Care & Wake Behavior */}
      <div className="grid grid-cols-1 xl:grid-cols-2 gap-3.5">
        {/* Battery Charge Limit */}
        <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3">
          <div className="flex items-center justify-between gap-2">
            <div className="flex items-center gap-2">
              <ShieldCheck className="w-4 h-4 text-emerald-500" />
              <div>
                <div className="text-xs font-bold text-fg">USB-C Charge Limit</div>
                <div className="text-[11px] text-fg-muted">Protects LiPo battery when kept plugged in</div>
              </div>
            </div>
            <span className="text-xs font-mono font-bold text-emerald-600 dark:text-emerald-300">{chargeLimit}%</span>
          </div>

          <div className="grid grid-cols-3 gap-2">
            {CHARGE_LIMIT_OPTIONS.map((opt) => {
              const active = chargeLimit === opt.pct;
              return (
                <button
                  key={opt.pct}
                  type="button"
                  onClick={() => update({ charge_limit_pct: opt.pct })}
                  className={`rounded-xl px-3 py-2 text-left border transition-all cursor-pointer ${
                    active
                      ? "bg-emerald-500/12 border-emerald-500/55 shadow-xs"
                      : "bg-surface border-border-subtle hover:border-border-strong"
                  }`}
                >
                  <div
                    className={`text-sm font-mono font-bold ${
                      active ? "text-emerald-700 dark:text-emerald-300" : "text-fg"
                    }`}
                  >
                    {opt.label}
                  </div>
                  <div className="text-[10px] text-fg-muted mt-0.5">{opt.sub}</div>
                </button>
              );
            })}
          </div>

          <p className="text-[11px] text-fg-muted leading-snug">
            Pauses charging near the limit and resumes automatically 10% below. Always resets to active charging on
            battery disconnect.
          </p>
        </div>

        {/* Display & Wake Options */}
        <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3">
          <div className="flex items-center gap-2">
            <Sparkles className="w-4 h-4 text-amber-500" />
            <div>
              <div className="text-xs font-bold text-fg">Display &amp; Wake Behavior</div>
              <div className="text-[11px] text-fg-muted">Brightness, auto-dim &amp; wake triggers</div>
            </div>
          </div>

          {/* PWM Backlight Brightness */}
          <div className="rounded-xl bg-surface border border-border-subtle p-3 space-y-2.5">
            <div className="flex items-center justify-between gap-2">
              <div className="flex items-center gap-1.5 text-xs font-semibold text-fg">
                <Sun className="w-3.5 h-3.5 text-amber-500" />
                Display Brightness
              </div>
              <span className="text-xs font-mono font-bold text-amber-600 dark:text-amber-300">
                {brightnessPct}%
              </span>
            </div>

            <input
              type="range"
              min={10}
              max={100}
              step={5}
              value={brightnessPct}
              onChange={(e) => update({ display_brightness_pct: Number(e.target.value) })}
              className="w-full accent-amber-500 h-1.5 bg-surface-3 rounded-lg cursor-pointer"
            />

            <div className="flex flex-wrap gap-1.5">
              {BRIGHTNESS_PRESETS.map((pct) => {
                const active = brightnessPct === pct;
                return (
                  <button
                    key={pct}
                    type="button"
                    onClick={() => update({ display_brightness_pct: pct })}
                    className={`px-2 py-0.5 rounded-lg text-[10px] font-mono font-semibold border transition-all cursor-pointer ${
                      active
                        ? "bg-amber-500 text-white border-amber-500 shadow-xs"
                        : "bg-surface-2 text-fg-secondary border-border-subtle hover:border-border-strong hover:text-fg"
                    }`}
                  >
                    {pct}%
                  </button>
                );
              })}
            </div>
            <p className="text-[10px] text-fg-muted leading-snug">
              XTAL-clocked 10 kHz PWM (flicker-free). Automatically dims to 15% during the final 10s before Display Off.
            </p>
          </div>

          <ToggleRow
            title="Shake to Wake"
            description="Wake the display by shaking while Display Off. Keeps accelerometer active (50 Hz) and never resets Auto Power-Off."
            checked={cfg.display_shake_wake ?? false}
            onChange={(checked) => update({ display_shake_wake: checked })}
            accent="amber"
          />
        </div>
      </div>
    </div>
  );
};
