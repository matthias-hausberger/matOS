import React, { useState } from "react";
import {
  AlertTriangle,
  ArrowDown,
  ArrowUp,
  Eye,
  EyeOff,
  Plus,
  Radio,
  Trash2,
  Wifi,
} from "lucide-react";
import { DeviceConfigApi } from "./useDeviceConfig";
import { WifiEntry, getWifiList } from "./types";
import { ToggleRow } from "./controls";
import { IS_WEB } from "../../companion/env";

export const ConnectivitySettings: React.FC<{ dc: DeviceConfigApi }> = ({ dc }) => {
  const cfg = dc.cfg!;
  const update = dc.update;
  const selectedDevice = dc.selectedDevice;
  const [showPassIdx, setShowPassIdx] = useState<number | null>(null);
  const wifiList = getWifiList(cfg);

  const radioWifi = cfg.radio_wifi ?? true;
  const radioBle = cfg.radio_ble ?? true;

  const setWifiList = (next: WifiEntry[]) => {
    update({
      wifi_networks: next,
      wifi_ssid: next[0]?.ssid ?? "",
      wifi_password: next[0]?.password ?? "",
    });
  };
  const updateWifiRow = (idx: number, patch: Partial<WifiEntry>) => {
    setWifiList(wifiList.map((row, i) => (i === idx ? { ...row, ...patch } : row)));
  };
  const moveWifiRow = (idx: number, dir: -1 | 1) => {
    const target = idx + dir;
    if (target < 0 || target >= wifiList.length) return;
    const next = [...wifiList];
    [next[idx], next[target]] = [next[target], next[idx]];
    setWifiList(next);
  };
  const removeWifiRow = (idx: number) => {
    setWifiList(wifiList.filter((_, i) => i !== idx));
    if (showPassIdx === idx) setShowPassIdx(null);
  };
  const addWifiRow = () => {
    if (wifiList.length >= 6) return;
    setWifiList([...wifiList, { ssid: "", password: "" }]);
  };

  const bothWirelessOff = !radioWifi && !radioBle;

  return (
    <div className="space-y-4">
      <div>
        <h4 className="text-xs font-bold uppercase tracking-wider text-fg-muted">
          Connectivity, Radios &amp; Wi-Fi
        </h4>
        <p className="text-xs text-fg-muted mt-0.5">
          Control hardware radios and saved Wi-Fi networks. The Companion picks the best link
          ({IS_WEB ? "USB-C → Bluetooth" : "USB-C → Wi-Fi → Bluetooth"}).
        </p>
      </div>

      {/* Hardware Radios */}
      <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3">
        <div className="flex items-center gap-2">
          <Radio className="w-4 h-4 text-sky-500" />
          <div>
            <div className="text-xs font-bold text-fg">Hardware Radios</div>
            <div className="text-[11px] text-fg-muted">On-demand radio control saves battery when idle</div>
          </div>
        </div>

        <div className="grid grid-cols-1 md:grid-cols-2 gap-2.5">
          <ToggleRow
            title="Wi-Fi Radio"
            description={radioWifi ? "On-Demand (wakes for Clockify/Weather without BLE, Wi-Fi PTT & OTA; sleeps after 20s on battery)" : "Completely OFF (no Internet or LAN)"}
            checked={radioWifi}
            onChange={(checked) => update({ radio_wifi: checked })}
            accent="emerald"
          />
          <ToggleRow
            title="Bluetooth LE Radio"
            description={radioBle ? "Always ready off USB-C (ultra-low-power standby when display off; PTT, Live Settings & BLE-OTA)" : "Completely OFF (all BLE disabled)"}
            checked={radioBle}
            onChange={(checked) => update({ radio_ble: checked })}
            accent="sky"
          />
        </div>

        {bothWirelessOff && !dc.isEmulator && (
          <div className="rounded-xl bg-amber-500/12 border border-amber-500/35 px-3 py-2 text-[11px] text-amber-800 dark:text-amber-200 flex items-center gap-2">
            <AlertTriangle className="w-3.5 h-3.5 text-amber-500 shrink-0" />
            <span>
              Both wireless radios are disabled — after saving, you&apos;ll need USB-C or the on-stick Settings menu to reconnect.
            </span>
          </div>
        )}
      </div>

      {/* Multi-Wi-Fi Priority List */}
      <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3">
        <div className="flex items-center justify-between gap-2">
          <div className="flex items-center gap-2">
            <Wifi className="w-4 h-4 text-emerald-500" />
            <div>
              <div className="text-xs font-bold text-fg">
                Wi-Fi Networks <span className="font-mono text-fg-muted font-normal">({wifiList.length}/6)</span>
              </div>
              <div className="text-[11px] text-fg-muted">Tried top-to-bottom in priority order</div>
            </div>
          </div>
          <button
            type="button"
            disabled={wifiList.length >= 6}
            onClick={addWifiRow}
            className="inline-flex items-center gap-1 px-2.5 py-1.5 rounded-xl text-[11px] font-semibold bg-emerald-500/12 hover:bg-emerald-500/20 text-emerald-700 dark:text-emerald-300 border border-emerald-500/30 disabled:opacity-40 cursor-pointer"
          >
            <Plus className="w-3.5 h-3.5" />
            Add Wi-Fi
          </button>
        </div>

        {dc.isEmulator && (
          <div className="rounded-xl bg-orange-500/10 border border-orange-500/25 px-3 py-2 text-[11px] text-orange-800 dark:text-orange-200">
            Emulator uses its virtual SoftAP network from Develop → Simulator Config (Wi-Fi edits here apply to real sticks).
          </div>
        )}

        {wifiList.length === 0 ? (
          <div className="rounded-xl border border-dashed border-border px-4 py-5 text-center text-xs text-fg-muted">
            No Wi-Fi networks configured — device will stay offline over Wi-Fi.
          </div>
        ) : (
          <div className="space-y-2">
            {wifiList.map((net, idx) => {
              const isConnectedHere = Boolean(
                selectedDevice?.ssid &&
                  net.ssid &&
                  selectedDevice.ssid === net.ssid &&
                  selectedDevice.transports.includes("wifi")
              );
              const pwVisible = showPassIdx === idx;
              return (
                <div
                  key={idx}
                  className={`rounded-xl border p-2.5 space-y-2 transition-colors ${
                    isConnectedHere
                      ? "bg-emerald-500/8 border-emerald-500/40"
                      : "bg-surface border-border-subtle"
                  }`}
                >
                  <div className="flex items-center justify-between gap-2">
                    <div className="flex items-center gap-1.5">
                      <span className="text-[10px] font-mono font-bold px-1.5 py-0.5 rounded bg-surface-2 text-fg-secondary border border-border-subtle">
                        #{idx + 1}
                      </span>
                      {idx === 0 && (
                        <span className="text-[10px] font-mono text-emerald-600 dark:text-emerald-400">Primary</span>
                      )}
                      {isConnectedHere && (
                        <span className="text-[9px] font-mono font-bold px-1.5 py-0.5 rounded-full bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/35">
                          Connected
                        </span>
                      )}
                    </div>
                    <div className="flex items-center gap-1">
                      <button
                        type="button"
                        disabled={idx === 0}
                        onClick={() => moveWifiRow(idx, -1)}
                        title="Move up"
                        className="p-1 rounded-lg bg-surface-2 hover:bg-surface-3 text-fg-secondary border border-border-subtle disabled:opacity-30 cursor-pointer"
                      >
                        <ArrowUp className="w-3 h-3" />
                      </button>
                      <button
                        type="button"
                        disabled={idx === wifiList.length - 1}
                        onClick={() => moveWifiRow(idx, 1)}
                        title="Move down"
                        className="p-1 rounded-lg bg-surface-2 hover:bg-surface-3 text-fg-secondary border border-border-subtle disabled:opacity-30 cursor-pointer"
                      >
                        <ArrowDown className="w-3 h-3" />
                      </button>
                      <button
                        type="button"
                        onClick={() => removeWifiRow(idx)}
                        title="Remove network"
                        className="p-1 rounded-lg bg-rose-500/10 hover:bg-rose-500/20 text-rose-600 dark:text-rose-300 border border-rose-500/25 cursor-pointer"
                      >
                        <Trash2 className="w-3 h-3" />
                      </button>
                    </div>
                  </div>
                  <div className="grid grid-cols-1 sm:grid-cols-2 gap-2">
                    <input
                      type="text"
                      value={net.ssid}
                      onChange={(e) => updateWifiRow(idx, { ssid: e.target.value })}
                      placeholder="Network name (SSID)"
                      className="w-full px-2.5 py-1.5 rounded-lg bg-input border border-border text-xs font-mono text-fg placeholder:text-fg-faint focus:border-emerald-500 focus:outline-none"
                    />
                    <div className="relative">
                      <input
                        type={pwVisible ? "text" : "password"}
                        value={net.password}
                        onChange={(e) => updateWifiRow(idx, { password: e.target.value })}
                        placeholder="Password"
                        className="w-full pl-2.5 pr-8 py-1.5 rounded-lg bg-input border border-border text-xs font-mono text-fg placeholder:text-fg-faint focus:border-emerald-500 focus:outline-none"
                      />
                      <button
                        type="button"
                        onClick={() => setShowPassIdx(pwVisible ? null : idx)}
                        title={pwVisible ? "Hide password" : "Show password"}
                        className="absolute right-2 top-1/2 -translate-y-1/2 text-fg-faint hover:text-fg cursor-pointer"
                      >
                        {pwVisible ? <EyeOff className="w-3.5 h-3.5" /> : <Eye className="w-3.5 h-3.5" />}
                      </button>
                    </div>
                  </div>
                </div>
              );
            })}
          </div>
        )}
      </div>
    </div>
  );
};
