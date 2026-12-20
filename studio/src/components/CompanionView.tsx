import React, { useEffect, useRef, useState } from "react";
import { Bluetooth, Check, Link2, Lock, Plus, Smartphone, Trash2, Usb, X } from "lucide-react";
import { bluetoothSupported, serialSupported } from "../companion/env";
import type { CompanionController } from "../companion/useCompanion";
import { evaluateCompatibility } from "../companion/version";
import { ClockifyCard } from "./ClockifyCard";
import { ConnectModal } from "./ConnectModal";
import { DeploySection } from "./DeploySection";
import { DeviceConfigCard, SettingsTab } from "./DeviceConfigCard";
import { DeviceSelectorBar } from "./DeviceSelectorBar";
import { PushToTalkCard } from "./PushToTalkCard";
import { UpdateStatusBanner } from "./UpdateStatusBanner";
import { WalkieTalkieCard } from "./WalkieTalkieCard";
import { WeatherCard } from "./WeatherCard";
import { getEnabledApps } from "./settings/types";
import { ReleaseChannel } from "../types";
import { useDeviceConfig } from "./settings/useDeviceConfig";

const errText = (e: unknown) => (e instanceof Error ? e.message : String(e));

/** The Companion: used by the hosted web app and by MatOS Studio's Connect tab in local development. */
export const CompanionView: React.FC<{ c: CompanionController }> = ({ c }) => {
  const { pairing, selectedDevice } = c;
  const [pairCodes, setPairCodes] = useState<Record<string, string>>({});
  const [pairError, setPairError] = useState<string | null>(null);
  const [pinInput, setPinInput] = useState("");
  const [pairingNow, setPairingNow] = useState(false);
  const [linkError, setLinkError] = useState<string | null>(null);
  const [openAddModal, setOpenAddModal] = useState(false);
  const [connectOpen, setConnectOpen] = useState(false);
  const [settingsFocus, setSettingsFocus] = useState<{ tab: SettingsTab; seq: number } | null>(null);
  const autoScannedRef = useRef(false);
  const settingsCardRef = useRef<HTMLDivElement | null>(null);

  useEffect(() => {
    if (!autoScannedRef.current) {
      autoScannedRef.current = true;
      c.scan().catch(() => {});
    }
  }, [c]);

  const isUnlocked = Boolean(selectedDevice?.paired);
  const compat = evaluateCompatibility(selectedDevice?.version);
  // An unreachable stick has no known firmware; that is not a compatibility problem
  const deviceOffline = Boolean(selectedDevice && selectedDevice.kind === "hardware" && !selectedDevice.online);
  const bleHere = Boolean(selectedDevice && c.isBleFor(selectedDevice.id));
  const usbHere = Boolean(selectedDevice && c.isUsbFor(selectedDevice.id));

  // Local development: ask the server for the version of a Wi-Fi stick until it is known and compatible
  const devId = selectedDevice?.id || "";
  const devOnline = Boolean(selectedDevice?.online);
  const devIp = !c.isWeb && selectedDevice?.transports.includes("wifi") ? selectedDevice?.ip || "" : "";
  const devVersion = selectedDevice?.version || "";
  useEffect(() => {
    if (!devId || !devOnline || !devIp) return;
    if (devVersion && compat.compatible) return;
    const doProbe = () => {
      fetch(`/api/devices/${encodeURIComponent(devId)}/probe-version`, { method: "POST" }).catch(() => {});
    };
    doProbe();
    if (!compat.compatible) {
      const timer = window.setInterval(doProbe, 6000);
      return () => window.clearInterval(timer);
    }
  }, [devId, devOnline, devIp, devVersion, compat.compatible]);

  // Strict Compatibility Gate: NEVER pull or push live settings while stick firmware is incompatible with this Companion!
  const dc = useDeviceConfig(compat.compatible ? selectedDevice : null, c.configTransport);

  // The update channel lives on the stick: follow it when the stick reports one (a local build stays a local build)
  const stickChannel = dc.cfg?.update_channel;
  const companionChannel = c.matos?.release_channel;
  useEffect(() => {
    if (!stickChannel || companionChannel === "local" || companionChannel === stickChannel) return;
    void c.setChannel(stickChannel).catch(() => {});
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selectedDevice?.id, stickChannel]);

  const changeChannel = async (ch: ReleaseChannel) => {
    if (ch !== "local" && dc.cfg && dc.canSave) {
      await dc.saveKeys("update_channel", ["update_channel"], { ...dc.cfg, update_channel: ch });
    }
    await c.setChannel(ch);
  };

  useEffect(() => {
    setPinInput("");
    setPairError(null);
  }, [selectedDevice?.id]);

  // Local development: keep the Mac-side Wispr hotkey bridge in sync with the selected stick's settings
  useEffect(() => {
    if (c.isWeb || !dc.cfg) return;
    fetch("/api/companion/wispr", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        enabled: dc.cfg.wispr_enabled ?? false,
        hotkey: dc.cfg.wispr_hotkey ?? "fn",
      }),
    }).catch(() => {});
  }, [c.isWeb, dc.cfg?.wispr_enabled, dc.cfg?.wispr_hotkey, selectedDevice?.id]);

  const submitPin = async () => {
    if (!selectedDevice || pinInput.length !== 4 || pairingNow) return;
    setPairingNow(true);
    setPairError(null);
    try {
      await c.pairWithPin(selectedDevice.id, pinInput);
      setPinInput("");
    } catch (err) {
      setPairError(errText(err));
    } finally {
      setPairingNow(false);
    }
  };

  const link = async (fn: () => Promise<void>) => {
    setLinkError(null);
    try {
      await fn();
    } catch (e) {
      setLinkError(errText(e));
    }
  };

  const jumpToSettingsTab = (tab: SettingsTab) => {
    setSettingsFocus({ tab, seq: Date.now() });
    window.setTimeout(() => {
      settingsCardRef.current?.scrollIntoView({ behavior: "smooth", block: "start" });
    }, 60);
  };

  const enabledApps = getEnabledApps(dc.cfg);
  const clockifyEnabled = enabledApps.includes("clockify");
  const weatherEnabled = enabledApps.includes("weather");
  const micPttEnabled = enabledApps.includes("mic_ptt");
  const walkieEnabled = enabledApps.includes("walkie");
  const totalToolCards =
    (clockifyEnabled && dc.cfg ? 1 : 0) +
    (weatherEnabled && dc.cfg ? 1 : 0) +
    (micPttEnabled ? 1 : 0) +
    (walkieEnabled ? 1 : 0);

  return (
    <div className="flex-1 overflow-y-auto px-5 py-6 sm:px-8 sm:py-8 bg-canvas">
      <div className="max-w-6xl mx-auto space-y-8">
        {/* 1. COMPACT TOP BAR: Device Dropdown (incl. Scan & Add Device) + Check for Updates */}
        <DeviceSelectorBar
          c={c}
          openAddModalExternal={openAddModal}
          onCloseAddModalExternal={() => setOpenAddModal(false)}
        />

        {linkError && (
          <div className="rounded-xl bg-rose-500/10 border border-rose-500/30 px-4 py-2.5 text-xs text-rose-700 dark:text-rose-300">
            {linkError}
          </div>
        )}

        {/* 1b. TOP UPDATE & COMPATIBILITY BANNER (directly under Device Selector & Check for Updates) */}
        {selectedDevice && deviceOffline && (
          <section className="rounded-2xl border border-sky-500/40 bg-sky-500/8 dark:bg-sky-950/30 p-5 shadow-card flex flex-col sm:flex-row sm:items-center justify-between gap-4">
            <div className="flex items-start gap-3 min-w-0">
              <div className="w-10 h-10 rounded-xl bg-sky-500/15 border border-sky-500/35 text-sky-600 dark:text-sky-300 flex items-center justify-center shrink-0">
                <Link2 className="w-5 h-5" />
              </div>
              <div className="min-w-0 space-y-1">
                <h3 className="text-sm font-bold text-fg">{selectedDevice.name} is not connected</h3>
                <p className="text-xs text-fg-secondary leading-relaxed">
                  {c.bleState.status === "waiting" && c.bleState.name === selectedDevice.id
                    ? "Bluetooth reconnects automatically as soon as the stick is awake and nearby."
                    : `Connect it over Bluetooth${c.isWeb ? "" : ", Wi-Fi"} or USB-C to see its firmware, tools and settings.`}
                </p>
              </div>
            </div>
            <div className="flex items-center gap-2 shrink-0">
              <button
                type="button"
                title="Remove this stick and its pairing from this browser"
                onClick={() => {
                  if (window.confirm(`Forget ${selectedDevice.name}? You can pair it again later with a code from the stick.`))
                    void c.forget(selectedDevice.id);
                }}
                className="inline-flex items-center gap-1.5 px-3 py-2 rounded-xl text-xs font-semibold text-fg-muted hover:text-rose-600 dark:hover:text-rose-300 hover:bg-rose-500/10 cursor-pointer"
              >
                <Trash2 className="w-3.5 h-3.5" />
                Forget
              </button>
              <button
                type="button"
                onClick={() => setConnectOpen(true)}
                className="inline-flex items-center gap-1.5 px-4 py-2 rounded-xl text-xs font-bold bg-sky-500 hover:bg-sky-600 text-white shadow-xs cursor-pointer"
              >
                <Link2 className="w-3.5 h-3.5" />
                Connect
              </button>
            </div>
          </section>
        )}
        {connectOpen && selectedDevice && (
          <ConnectModal c={c} device={selectedDevice} onClose={() => setConnectOpen(false)} />
        )}

        {selectedDevice && !deviceOffline && (
          <UpdateStatusBanner
            c={c}
            selectedDevice={selectedDevice}
            compat={compat}
            onOpenFirmwareSettings={() => jumpToSettingsTab("firmware")}
          />
        )}

        {/* Incoming Wireless Pairing Banner */}
        {(pairing?.pending?.length ?? 0) > 0 && (
          <section className="rounded-2xl border border-emerald-500/45 bg-emerald-500/8 dark:bg-emerald-950/30 p-5 space-y-3 shadow-card">
            <div className="flex items-center gap-2 text-xs font-bold text-emerald-700 dark:text-emerald-300">
              <Link2 className="w-4 h-4 animate-pulse" />
              Wi-Fi Pairing Request — enter the 4-digit PIN shown on the stick display
            </div>
            {pairError && (
              <div className="rounded-xl bg-rose-500/12 border border-rose-500/35 px-3 py-1.5 text-xs text-rose-700 dark:text-rose-300">
                {pairError}
              </div>
            )}
            <div className="space-y-2">
              {pairing!.pending.map((req) => {
                const entered = pairCodes[req.id] || "";
                return (
                  <div
                    key={req.id}
                    className="rounded-xl bg-surface border border-emerald-500/35 px-4 py-3 flex flex-col sm:flex-row sm:items-center justify-between gap-3"
                  >
                    <div className="min-w-0">
                      <div className="text-sm font-bold text-fg truncate">{req.name}</div>
                      <div className="text-[11px] font-mono text-fg-muted">
                        IP {req.ip} · v{req.version}
                      </div>
                    </div>
                    <div className="flex items-center gap-2 shrink-0">
                      <input
                        type="text"
                        inputMode="numeric"
                        maxLength={4}
                        placeholder="PIN"
                        value={entered}
                        onChange={(e) => {
                          setPairError(null);
                          setPairCodes((prev) => ({
                            ...prev,
                            [req.id]: e.target.value.replace(/\D/g, "").slice(0, 4),
                          }));
                        }}
                        className="w-24 px-2.5 py-2 rounded-xl bg-input border border-orange-500/45 text-center font-mono text-sm font-bold tracking-widest text-orange-600 dark:text-orange-300 focus:border-emerald-500 focus:outline-none"
                      />
                      <button
                        type="button"
                        disabled={entered.length !== 4}
                        onClick={async () => {
                          setPairError(null);
                          try {
                            await c.pairWithPin(req.id, entered);
                          } catch (e) {
                            setPairError(errText(e));
                          }
                        }}
                        className="inline-flex items-center gap-1.5 px-3.5 py-2 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white disabled:opacity-40 cursor-pointer"
                      >
                        <Check className="w-3.5 h-3.5" />
                        Pair
                      </button>
                      <button
                        type="button"
                        onClick={() => c.rejectPair(req.id)}
                        className="p-2 rounded-xl bg-surface-2 hover:bg-rose-500/15 text-fg-secondary hover:text-rose-600 dark:hover:text-rose-300 border border-border cursor-pointer"
                      >
                        <X className="w-3.5 h-3.5" />
                      </button>
                    </div>
                  </div>
                );
              })}
            </div>
          </section>
        )}

        {/* EMPTY STATE: No hardware stick found yet */}
        {!selectedDevice ? (
          <section className="rounded-2xl border border-dashed border-border bg-surface shadow-card p-12 text-center space-y-4">
            <div className="w-12 h-12 rounded-2xl bg-orange-500/12 border border-orange-500/25 flex items-center justify-center text-orange-500 mx-auto">
              <Smartphone className="w-6 h-6" />
            </div>
            <div className="space-y-1 max-w-md mx-auto">
              <h2 className="text-base font-bold text-fg">Connect your first M5StickS3</h2>
              <p className="text-xs text-fg-muted leading-relaxed">
                Plug in a brand-new stick via <strong className="text-fg-secondary">USB-C</strong> to install MatOS in one
                click, or connect a stick that already runs MatOS over <strong className="text-fg-secondary">Bluetooth</strong>.
              </p>
            </div>
            <div className="flex flex-wrap items-center justify-center gap-2">
              <button
                type="button"
                onClick={() => setOpenAddModal(true)}
                className="inline-flex items-center gap-2 px-5 py-2.5 rounded-xl text-xs font-bold bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400 text-white shadow-sm cursor-pointer"
              >
                <Plus className="w-4 h-4" />
                Add Device
              </button>
              <button
                type="button"
                disabled={!bluetoothSupported()}
                onClick={() => link(c.connectBluetooth)}
                className="inline-flex items-center gap-2 px-4 py-2.5 rounded-xl text-xs font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-45 cursor-pointer"
              >
                <Bluetooth className="w-4 h-4 text-sky-500" />
                Connect Bluetooth
              </button>
              <button
                type="button"
                disabled={!serialSupported()}
                onClick={() => link(c.connectUsb)}
                className="inline-flex items-center gap-2 px-4 py-2.5 rounded-xl text-xs font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-45 cursor-pointer"
              >
                <Usb className="w-4 h-4 text-amber-500" />
                Connect USB-C
              </button>
            </div>
          </section>
        ) : !compat.compatible ? (
          /* INCOMPATIBLE FIRMWARE / NO FIRMWARE: Hide all Tools & Settings to prevent accidental overrides! */
          !deviceOffline && compat.status !== "too_new" ? (
            <DeploySection c={c} selectedDevice={selectedDevice} onChannelChange={changeChannel} defaultOpen
            />
          ) : null
        ) : !isUnlocked ? (
          /* UNPAIRED STICK: 2-column Pairing Gate + Deploy (for fresh USB-C flashing) */
          <div className="grid grid-cols-1 lg:grid-cols-2 gap-6 items-start">
            <section className="rounded-2xl border border-amber-500/40 bg-surface shadow-card p-6 space-y-4">
              <div className="flex items-start gap-3">
                <div className="w-10 h-10 rounded-xl bg-amber-500/15 border border-amber-500/35 flex items-center justify-center text-amber-600 dark:text-amber-300 shrink-0">
                  <Lock className="w-5 h-5" />
                </div>
                <div className="space-y-1">
                  <h3 className="text-sm font-bold text-fg">
                    Pair {selectedDevice.name} to unlock Tools &amp; Settings
                  </h3>
                  <p className="text-xs text-fg-muted leading-relaxed">
                    Open{" "}
                    <code className="px-1.5 py-0.5 rounded bg-surface-2 border border-border-subtle text-sky-700 dark:text-sky-300">
                      Settings → Studio → Pairing
                    </code>{" "}
                    on the stick, hold <strong className="text-fg-secondary">M5</strong>, and enter the 4-digit PIN below.
                  </p>
                </div>
              </div>

              {usbHere && (
                <button
                  type="button"
                  disabled={pairingNow}
                  onClick={async () => {
                    setPairingNow(true);
                    setPairError(null);
                    try {
                      await c.pairOverUsb(selectedDevice.id);
                    } catch (err) {
                      setPairError(errText(err));
                    } finally {
                      setPairingNow(false);
                    }
                  }}
                  className="w-full inline-flex items-center justify-center gap-1.5 px-4 py-2.5 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white disabled:opacity-40 cursor-pointer"
                >
                  <Usb className="w-4 h-4" />
                  {pairingNow ? "Pairing…" : "Pair over USB-C (no PIN needed)"}
                </button>
              )}

              {bleHere || pairing?.pending.some((p) => p.id === selectedDevice.id) ? (
                <div className="flex flex-wrap items-center gap-2">
                  <input
                    type="text"
                    inputMode="numeric"
                    maxLength={4}
                    placeholder="4-digit PIN"
                    value={pinInput}
                    onChange={(e) => {
                      setPairError(null);
                      setPinInput(e.target.value.replace(/\D/g, "").slice(0, 4));
                    }}
                    onKeyDown={(e) => {
                      if (e.key === "Enter") submitPin();
                    }}
                    className="w-32 px-3 py-2.5 rounded-xl bg-input border border-amber-500/50 text-center font-mono text-base font-extrabold tracking-widest text-amber-700 dark:text-amber-300 placeholder:text-fg-faint placeholder:text-xs placeholder:tracking-normal focus:border-emerald-500 focus:outline-none"
                  />
                  <button
                    type="button"
                    disabled={pinInput.length !== 4 || pairingNow}
                    onClick={submitPin}
                    className="inline-flex items-center gap-1.5 px-4 py-2.5 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white disabled:opacity-40 cursor-pointer"
                  >
                    <Check className="w-4 h-4" />
                    {pairingNow ? "Verifying PIN…" : "Pair with PIN"}
                  </button>
                </div>
              ) : (
                <button
                  type="button"
                  disabled={!bluetoothSupported()}
                  onClick={() => link(c.connectBluetooth)}
                  className="inline-flex items-center gap-1.5 px-4 py-2.5 rounded-xl text-xs font-bold bg-sky-500 hover:bg-sky-600 text-white disabled:opacity-40 cursor-pointer"
                >
                  <Bluetooth className="w-4 h-4" />
                  Connect over Bluetooth to enter the PIN
                </button>
              )}

              {pairError && (
                <div className="rounded-xl bg-rose-500/12 border border-rose-500/35 px-3.5 py-2 text-xs text-rose-700 dark:text-rose-300">
                  {pairError}
                </div>
              )}
            </section>

            <DeploySection c={c} selectedDevice={selectedDevice} onChannelChange={changeChannel} />
          </div>
        ) : (
          /* PAIRED STICK: Clean 2-column Tool Cards + Unified Settings Hub (Apps & Tools + Power + Connectivity + Tools + Firmware) */
          <div className="space-y-8">
            {/* SECTION A: TOOL-SPECIFIC LIVE CARDS (2-Column Grid — only enabled tools!) */}
            {(clockifyEnabled || weatherEnabled || micPttEnabled || walkieEnabled) && (
              <div className="grid grid-cols-1 lg:grid-cols-2 gap-6">
                {clockifyEnabled && dc.cfg && (
                  <ClockifyCard
                    cfg={dc.cfg}
                    onOpenSettings={() => jumpToSettingsTab("clockify")}
                  />
                )}

                {weatherEnabled && dc.cfg && (
                  <WeatherCard
                    location={dc.cfg.weather_location}
                    lat={dc.cfg.weather_lat}
                    lon={dc.cfg.weather_lon}
                    onOpenSettings={() => jumpToSettingsTab("weather")}
                  />
                )}

                {micPttEnabled && (
                  <PushToTalkCard
                    companion={c.ptt}
                    cfg={dc.cfg}
                    monitorEnabled={c.monitorEnabled}
                    onToggleMonitor={c.toggleMonitor}
                    onOpenSettings={() => jumpToSettingsTab("wispr")}
                    className={totalToolCards === 3 && !walkieEnabled ? "lg:col-span-2" : ""}
                  />
                )}

                {walkieEnabled && (
                  <WalkieTalkieCard
                    className={totalToolCards === 1 || totalToolCards === 3 ? "lg:col-span-2" : ""}
                  />
                )}
              </div>
            )}

            {/* SECTION B: UNIFIED COLLAPSIBLE SETTINGS HUB (Apps & Tools, Power & Display, Connectivity, Tool Settings, Firmware) */}
            <div ref={settingsCardRef}>
              <DeviceConfigCard
                dc={dc}
                focusTab={settingsFocus}
                isPluggedIn={
                  selectedDevice.online
                    ? Boolean(selectedDevice.usb || selectedDevice.usb_port)
                    : null
                }
                batteryPct={selectedDevice.battery_pct ?? null}
                firmwareProps={{ c, selectedDevice, onChannelChange: changeChannel }}
                onPairAgain={() => setOpenAddModal(true)}
              />
            </div>
          </div>
        )}
      </div>
    </div>
  );
};
