import React, { useEffect, useRef, useState } from "react";
import { createPortal } from "react-dom";
import {
  BatteryCharging,
  Bluetooth,
  BluetoothConnected,
  Check,
  ChevronDown,
  FlaskConical,
  Link2,
  Loader2,
  Lock,
  Plus,
  RefreshCw,
  ShieldCheck,
  Smartphone,
  Usb,
  Wifi,
  X,
} from "lucide-react";
import type { CompanionController } from "../companion/useCompanion";
import { bluetoothSupported, LOCAL_ONLY_HINT, serialSupported } from "../companion/env";
import { ReleaseChannel } from "../types";

interface Props {
  c: CompanionController;
  openAddModalExternal?: boolean;
  onCloseAddModalExternal?: () => void;
}

const REMOTE_CHANNELS: { id: ReleaseChannel; label: string; badge: string; desc: string }[] = [
  {
    id: "stable",
    label: "Stable",
    badge: "Recommended",
    desc: "Verified stable releases only (no beta/alpha updates)",
  },
  {
    id: "beta",
    label: "Beta",
    badge: "Pre-Release",
    desc: "Includes Beta & RC pre-releases (e.g., v0.10.25-beta1)",
  },
  {
    id: "alpha",
    label: "Alpha / Nightly",
    badge: "Testing",
    desc: "All builds including Alpha & Nightly for testing",
  },
];

const LOCAL_CHANNEL: { id: ReleaseChannel; label: string; badge: string; desc: string } = {
  id: "local",
  label: "Local",
  badge: "Dev Only",
  desc: "Local ESP-IDF source build from this repo",
};

const errText = (e: unknown) => (e instanceof Error ? e.message : String(e));

export const DeviceSelectorBar: React.FC<Props> = ({ c, openAddModalExternal = false, onCloseAddModalExternal }) => {
  const { devices, selectedDevice, matos, pairing, bleState, serialState } = c;
  const [devMenuOpen, setDevMenuOpen] = useState(false);
  const [channelMenuOpen, setChannelMenuOpen] = useState(false);
  const [addModalOpen, setAddModalOpen] = useState(false);
  const [switchingChannel, setSwitchingChannel] = useState(false);
  const [checkingUpdates, setCheckingUpdates] = useState(false);
  const [linkError, setLinkError] = useState<string | null>(null);

  // Add Device modal state
  const [installingUsb, setInstallingUsb] = useState(false);
  const [usbInstallMsg, setUsbInstallMsg] = useState<{ ok: boolean; text: string } | null>(null);
  const [pairPins, setPairPins] = useState<Record<string, string>>({});
  const [pairErr, setPairErr] = useState<string | null>(null);
  const [pairingId, setPairingId] = useState<string | null>(null);

  const devWrapRef = useRef<HTMLDivElement | null>(null);
  const chWrapRef = useRef<HTMLDivElement | null>(null);

  useEffect(() => {
    if (openAddModalExternal) {
      setAddModalOpen(true);
    }
  }, [openAddModalExternal]);

  const closeAddModal = () => {
    setAddModalOpen(false);
    onCloseAddModalExternal?.();
  };

  useEffect(() => {
    const onDocClick = (e: MouseEvent) => {
      if (devWrapRef.current && !devWrapRef.current.contains(e.target as Node)) {
        setDevMenuOpen(false);
      }
      if (chWrapRef.current && !chWrapRef.current.contains(e.target as Node)) {
        setChannelMenuOpen(false);
      }
    };
    const onKey = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        setDevMenuOpen(false);
        setChannelMenuOpen(false);
        if (addModalOpen && !installingUsb) closeAddModal();
      }
    };
    document.addEventListener("mousedown", onDocClick);
    window.addEventListener("keydown", onKey);
    return () => {
      document.removeEventListener("mousedown", onDocClick);
      window.removeEventListener("keydown", onKey);
    };
  }, [addModalOpen, installingUsb]);

  useEffect(() => {
    if (addModalOpen) {
      setUsbInstallMsg(null);
      setPairErr(null);
      c.scan().catch(() => {});
    }
  }, [addModalOpen]);

  const isLocalDev = Boolean(!c.isWeb && matos?.idf_installed);
  const availableChannels = isLocalDev ? [LOCAL_CHANNEL, ...REMOTE_CHANNELS] : REMOTE_CHANNELS;
  const currentChannel: ReleaseChannel =
    matos?.release_channel || (isLocalDev ? "local" : "stable");
  const activeTransport = selectedDevice?.active_transport ?? null;
  const pendingPairs = pairing?.pending || [];
  const bleUp = bleState.status === "connected";
  const bleBusy = bleState.status === "connecting" || bleState.status === "reconnecting";
  const usbUp = serialState.status !== "idle";
  // Pairing again is always possible over a live link: the stick may have been unpaired or reset on its own
  const bleUnpaired = bleUp && bleState.name ? bleState.name : null;
  const usbUnpaired =
    serialState.status === "open" &&
    serialState.deviceId &&
    (serialState.stickPaired === false || !devices.find((d) => d.id === serialState.deviceId)?.paired)
      ? serialState.deviceId
      : null;

  const handleCheckUpdates = async () => {
    setCheckingUpdates(true);
    try {
      await c.checkForUpdates();
    } finally {
      setCheckingUpdates(false);
    }
  };

  const runLink = async (fn: () => Promise<void>) => {
    setLinkError(null);
    try {
      await fn();
    } catch (e) {
      setLinkError(errText(e));
    }
  };

  const pairItem = async (id: string, run: () => Promise<void>) => {
    setPairingId(id);
    setPairErr(null);
    try {
      await run();
      c.selectDevice(id);
      closeAddModal();
    } catch (e) {
      setPairErr(errText(e));
    } finally {
      setPairingId(null);
    }
  };

  const pinRow = (id: string, name: string, detail: string) => {
    const code = pairPins[id] || "";
    return (
      <div
        key={id}
        className="rounded-xl bg-surface border border-border px-3 py-2.5 flex items-center justify-between gap-2"
      >
        <div className="min-w-0">
          <div className="text-xs font-bold text-fg truncate">{name}</div>
          <div className="text-[10px] font-mono text-fg-muted">{detail}</div>
        </div>
        <div className="flex items-center gap-1.5 shrink-0">
          <input
            type="text"
            inputMode="numeric"
            maxLength={4}
            placeholder="PIN"
            value={code}
            onChange={(e) => {
              setPairErr(null);
              setPairPins((prev) => ({ ...prev, [id]: e.target.value.replace(/\D/g, "").slice(0, 4) }));
            }}
            className="w-20 px-2 py-1.5 rounded-lg bg-input border border-border text-center font-mono text-xs font-bold tracking-widest text-fg focus:border-emerald-500 focus:outline-none"
          />
          <button
            type="button"
            disabled={code.length !== 4 || pairingId === id}
            onClick={() => pairItem(id, () => c.pairWithPin(id, code))}
            className="px-3 py-1.5 rounded-lg text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white disabled:opacity-40 cursor-pointer"
          >
            {pairingId === id ? "…" : "Pair"}
          </button>
        </div>
      </div>
    );
  };

  return (
    <>
      {/* Compact Top Device Bar */}
      <div className="relative z-30 flex flex-wrap items-center justify-between gap-2.5">
        {/* Left: Compact Device Dropdown Selector */}
        <div ref={devWrapRef} className="relative flex items-center gap-2 min-w-0">
          <button
            type="button"
            onClick={() => setDevMenuOpen((o) => !o)}
            className={`inline-flex items-center gap-2.5 pl-3 pr-2.5 py-2 rounded-xl border transition-all cursor-pointer shadow-xs max-w-full ${
              devMenuOpen
                ? "bg-surface border-sky-500/60"
                : "bg-surface hover:bg-surface-2/70 border-border"
            }`}
          >
            <span
              className={`w-2 h-2 rounded-full shrink-0 ${
                selectedDevice?.online
                  ? "bg-emerald-500 shadow-[0_0_8px_#10b981]"
                  : "bg-fg-faint"
              }`}
            />
            <Smartphone className="w-4 h-4 text-sky-500 shrink-0" />
            <span className="text-xs font-bold text-fg truncate max-w-[160px] sm:max-w-[220px]">
              {selectedDevice ? selectedDevice.name : "No Stick Connected"}
            </span>

            {/* Minimized Active Link Pill */}
            {selectedDevice && (
              <span
                title={
                  activeTransport === "usb"
                    ? "Connected via USB-C (Priority: 1. USB-C → 2. Wi-Fi → 3. Bluetooth LE)"
                    : activeTransport === "wifi"
                    ? "Connected via Wi-Fi (Priority: 1. USB-C → 2. Wi-Fi → 3. Bluetooth LE)"
                    : activeTransport === "ble"
                    ? "Connected via Bluetooth LE (Priority: 1. USB-C → 2. Wi-Fi → 3. Bluetooth LE)"
                    : "Offline — stick unreachable"
                }
                className={`inline-flex items-center gap-1 text-[10px] font-mono font-semibold px-1.5 py-0.5 rounded-md border shrink-0 ${
                  activeTransport === "usb"
                    ? "bg-amber-500/15 text-amber-800 dark:text-amber-200 border-amber-500/40"
                    : activeTransport === "wifi"
                    ? "bg-emerald-500/15 text-emerald-800 dark:text-emerald-200 border-emerald-500/40"
                    : activeTransport === "ble"
                    ? "bg-sky-500/15 text-sky-800 dark:text-sky-200 border-sky-500/40"
                    : "bg-surface-2 text-fg-muted border-border-subtle"
                }`}
              >
                {activeTransport === "usb" ? (
                  <Usb className="w-2.5 h-2.5" />
                ) : activeTransport === "wifi" ? (
                  <Wifi className="w-2.5 h-2.5" />
                ) : activeTransport === "ble" ? (
                  <BluetoothConnected className="w-2.5 h-2.5" />
                ) : (
                  <Link2 className="w-2.5 h-2.5" />
                )}
                {activeTransport === "usb"
                  ? "USB-C"
                  : activeTransport === "wifi"
                  ? "Wi-Fi"
                  : activeTransport === "ble"
                  ? "BLE"
                  : "Offline"}
              </span>
            )}

            {selectedDevice?.battery_pct !== null && selectedDevice?.battery_pct !== undefined && (
              <span className="hidden sm:inline-flex items-center gap-0.5 text-[10px] font-mono text-fg-muted shrink-0">
                <BatteryCharging className="w-3 h-3 text-emerald-500" />
                {selectedDevice.battery_pct}%
              </span>
            )}

            <ChevronDown
              className={`w-3.5 h-3.5 text-fg-muted transition-transform shrink-0 ${
                devMenuOpen ? "rotate-180" : ""
              }`}
            />
          </button>

          {/* Device Dropdown Menu */}
          {devMenuOpen && (
            <div className="absolute left-0 top-full mt-2 w-80 sm:w-96 rounded-2xl border border-border bg-surface shadow-popover z-40 overflow-hidden">
              <div className="px-3.5 py-2.5 border-b border-border-subtle bg-surface-2/50 flex items-center justify-between gap-2">
                <span className="text-[10px] font-semibold uppercase tracking-wider text-fg-muted">
                  Your M5StickS3 Devices ({devices.length})
                </span>
                {!c.isWeb && (
                  <button
                    type="button"
                    disabled={c.scanning}
                    onClick={() => c.scan()}
                    title="Look for MatOS sticks on the local network"
                    className="inline-flex items-center gap-1 px-2 py-1 rounded-lg text-[10px] font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-50 cursor-pointer"
                  >
                    <RefreshCw className={`w-3 h-3 ${c.scanning ? "animate-spin" : ""}`} />
                    {c.scanning ? "Scanning…" : "Scan Wi-Fi"}
                  </button>
                )}
              </div>

              <div className="p-2 max-h-72 overflow-y-auto space-y-1">
                {devices.length === 0 ? (
                  <div className="px-3 py-4 text-center text-xs text-fg-muted">
                    No sticks connected yet. Connect one over Bluetooth or USB-C.
                  </div>
                ) : (
                  devices.map((dev) => {
                    const isSel = selectedDevice?.id === dev.id;
                    const dUsb = Boolean(dev.usb_port || dev.transports.includes("usb"));
                    const dWifi = Boolean(dev.ip && dev.transports.includes("wifi"));
                    const dBle = Boolean(dev.ble_connected || dev.transports.includes("ble"));
                    return (
                      <button
                        key={dev.id}
                        type="button"
                        onClick={() => {
                          c.selectDevice(dev.id);
                          setDevMenuOpen(false);
                        }}
                        className={`w-full text-left rounded-xl px-3 py-2.5 border transition-colors cursor-pointer flex items-center justify-between gap-2 ${
                          isSel
                            ? "bg-sky-500/10 border-sky-500/40"
                            : "bg-transparent border-transparent hover:bg-surface-2"
                        }`}
                      >
                        <div className="min-w-0 space-y-1">
                          <div className="flex items-center gap-1.5">
                            <span
                              className={`w-2 h-2 rounded-full shrink-0 ${
                                dev.online ? "bg-emerald-500" : "bg-fg-faint"
                              }`}
                            />
                            <span className="text-xs font-bold text-fg truncate">{dev.name}</span>
                            {dev.paired ? (
                              <ShieldCheck className="w-3 h-3 text-emerald-500 shrink-0" />
                            ) : (
                              <Lock className="w-3 h-3 text-amber-500 shrink-0" />
                            )}
                            {dev.version && (
                              <span className="text-[10px] font-mono text-fg-muted">
                                v{dev.version.replace(/^v/i, "")}
                              </span>
                            )}
                          </div>
                          <div className="flex items-center gap-1 text-[9px] font-mono">
                            <span
                              className={`px-1.5 py-0.5 rounded border ${
                                dUsb
                                  ? "bg-amber-500/15 text-amber-700 dark:text-amber-200 border-amber-500/40"
                                  : "bg-surface-2 text-fg-faint border-border-subtle"
                              }`}
                            >
                              USB
                            </span>
                            <span
                              className={`px-1.5 py-0.5 rounded border ${
                                dWifi
                                  ? "bg-emerald-500/15 text-emerald-700 dark:text-emerald-200 border-emerald-500/40"
                                  : "bg-surface-2 text-fg-faint border-border-subtle"
                              }`}
                            >
                              Wi-Fi
                            </span>
                            <span
                              className={`px-1.5 py-0.5 rounded border ${
                                dBle
                                  ? "bg-sky-500/15 text-sky-700 dark:text-sky-200 border-sky-500/40"
                                  : "bg-surface-2 text-fg-faint border-border-subtle"
                              }`}
                            >
                              BLE
                            </span>
                            {dev.ip && dWifi && (
                              <span className="text-fg-muted ml-1 truncate">{dev.ip}</span>
                            )}
                          </div>
                        </div>

                        <div className="flex items-center gap-1.5 shrink-0">
                          {dev.battery_pct !== null && (
                            <span className="text-[10px] font-mono text-fg-muted">{dev.battery_pct}%</span>
                          )}
                          {isSel && <Check className="w-4 h-4 text-sky-500" />}
                        </div>
                      </button>
                    );
                  })
                )}
              </div>

              <div className="p-2 border-t border-border-subtle bg-surface-2/40 space-y-1.5">
                <div className="grid grid-cols-2 gap-1.5">
                  <button
                    type="button"
                    disabled={!bluetoothSupported() || bleBusy}
                    onClick={() => runLink(bleUp ? c.disconnectBluetooth : c.connectBluetooth)}
                    title={bluetoothSupported() ? undefined : "This browser has no Web Bluetooth. Use Chrome or Edge."}
                    className="inline-flex items-center justify-center gap-1.5 py-2 px-2 rounded-xl text-[11px] font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-45 cursor-pointer"
                  >
                    {bleBusy ? <Loader2 className="w-3.5 h-3.5 animate-spin" /> : <Bluetooth className="w-3.5 h-3.5 text-sky-500" />}
                    {bleUp ? "Disconnect Bluetooth" : bleBusy ? "Connecting…" : "Connect Bluetooth"}
                  </button>
                  <button
                    type="button"
                    disabled={!serialSupported() || serialState.status === "flashing"}
                    onClick={() => runLink(usbUp ? c.disconnectUsb : c.connectUsb)}
                    title={serialSupported() ? undefined : "This browser has no Web Serial. Use Chrome or Edge."}
                    className="inline-flex items-center justify-center gap-1.5 py-2 px-2 rounded-xl text-[11px] font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-45 cursor-pointer"
                  >
                    <Usb className="w-3.5 h-3.5 text-amber-500" />
                    {usbUp ? "Disconnect USB-C" : "Connect USB-C"}
                  </button>
                </div>
                {(linkError || bleState.error) && (
                  <div className="rounded-lg bg-rose-500/10 border border-rose-500/30 px-2.5 py-1.5 text-[11px] text-rose-700 dark:text-rose-300">
                    {linkError || bleState.error}
                  </div>
                )}
                <button
                  type="button"
                  onClick={() => {
                    setDevMenuOpen(false);
                    setAddModalOpen(true);
                  }}
                  className="w-full inline-flex items-center justify-center gap-1.5 py-2 px-3 rounded-xl text-xs font-bold bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400 text-white cursor-pointer"
                >
                  <Plus className="w-3.5 h-3.5" />
                  Add Device
                </button>
              </div>
            </div>
          )}
        </div>

        {/* Right: Check for Updates Split-Button + Optional Channel Dropdown */}
        <div ref={chWrapRef} className="relative flex items-center shrink-0">
          <div className="inline-flex items-center rounded-xl border border-border bg-surface shadow-xs overflow-hidden">
            <button
              type="button"
              disabled={checkingUpdates}
              onClick={handleCheckUpdates}
              className="inline-flex items-center gap-2 px-3 py-2 text-xs font-semibold text-fg-secondary hover:text-fg hover:bg-surface-2/70 disabled:opacity-50 transition-colors cursor-pointer"
            >
              <RefreshCw className={`w-3.5 h-3.5 ${checkingUpdates ? "animate-spin" : ""}`} />
              <span>Check for Updates</span>
              <span
                className={`text-[10px] font-mono font-semibold px-1.5 py-0.5 rounded-md border ${
                  currentChannel === "local"
                    ? "bg-orange-500/12 text-orange-700 dark:text-orange-300 border-orange-500/30"
                    : currentChannel === "alpha"
                    ? "bg-violet-500/12 text-violet-700 dark:text-violet-300 border-violet-500/35"
                    : currentChannel === "beta"
                    ? "bg-amber-500/12 text-amber-700 dark:text-amber-300 border-amber-500/35"
                    : "bg-surface-2 text-fg-muted border-border-subtle"
                }`}
              >
                {currentChannel === "local"
                  ? "Local"
                  : currentChannel === "alpha"
                  ? "Alpha"
                  : currentChannel === "beta"
                  ? "Beta"
                  : "Stable"}
              </span>
            </button>

            <button
              type="button"
              onClick={() => setChannelMenuOpen((o) => !o)}
              title="Choose update channel"
              aria-label="Choose update channel"
              className="px-2 py-2 border-l border-border text-fg-muted hover:text-fg hover:bg-surface-2/70 transition-colors cursor-pointer"
            >
              <ChevronDown
                className={`w-3.5 h-3.5 transition-transform ${channelMenuOpen ? "rotate-180" : ""}`}
              />
            </button>
          </div>

          {channelMenuOpen && (
            <div className="absolute right-0 top-full mt-2 w-72 rounded-2xl border border-border bg-surface shadow-popover z-40 overflow-hidden">
              <div className="px-3.5 py-2.5 border-b border-border-subtle bg-surface-2/50 flex items-center gap-2">
                <FlaskConical className="w-3.5 h-3.5 text-fg-muted shrink-0" />
                <div>
                  <div className="text-xs font-bold text-fg">Update Channel</div>
                  <div className="text-[11px] text-fg-muted">
                    Where “Check for Updates” looks for firmware.
                  </div>
                </div>
              </div>

              <div className="p-2 space-y-1">
                {availableChannels.map((ch) => {
                  const active = currentChannel === ch.id;
                  return (
                    <button
                      key={ch.id}
                      type="button"
                      disabled={switchingChannel}
                      onClick={async () => {
                        setSwitchingChannel(true);
                        try {
                          await c.setChannel(ch.id);
                          setChannelMenuOpen(false);
                        } finally {
                          setSwitchingChannel(false);
                        }
                      }}
                      className={`w-full text-left rounded-xl px-3 py-2 border transition-colors cursor-pointer flex items-start justify-between gap-2 ${
                        active
                          ? "bg-sky-500/10 border-sky-500/40"
                          : "bg-transparent border-transparent hover:bg-surface-2"
                      }`}
                    >
                      <div className="min-w-0">
                        <div className="flex items-center gap-1.5">
                          <span className="text-xs font-bold text-fg">{ch.label}</span>
                          <span className="text-[9px] font-mono px-1.5 py-0.5 rounded bg-surface-2 text-fg-muted border border-border-subtle">
                            {ch.badge}
                          </span>
                        </div>
                        <div className="text-[10px] text-fg-muted mt-0.5 leading-snug">{ch.desc}</div>
                      </div>
                      {active && <Check className="w-4 h-4 text-sky-500 shrink-0 mt-0.5" />}
                    </button>
                  );
                })}
              </div>

              <div className="px-3.5 py-2 border-t border-border-subtle bg-surface-2/35 text-[11px] font-mono text-fg-muted truncate">
                {currentChannel === "local"
                  ? `Local source v${matos?.source_version || "?"}`
                  : matos?.latest_release_version
                  ? `Latest (${currentChannel}): v${matos.latest_release_version}`
                  : `No ${currentChannel} release found yet`}
              </div>
            </div>
          )}
        </div>
      </div>

      {/* Guided Add Device Modal */}
      {addModalOpen && createPortal(
        <div className="fixed inset-0 z-50 flex items-center justify-center bg-slate-950/55 dark:bg-black/70 backdrop-blur-sm p-4">
          <div className="w-full max-w-lg rounded-2xl border border-border bg-surface shadow-popover overflow-hidden">
            <div className="px-5 py-4 border-b border-border-subtle bg-surface-2/50 flex items-center justify-between">
              <div>
                <h3 className="text-sm font-bold text-fg">Add M5StickS3</h3>
                <p className="text-xs text-fg-muted">
                  Install MatOS on a brand-new USB-C stick or pair a stick that already runs MatOS.
                </p>
              </div>
              <button
                type="button"
                disabled={installingUsb}
                onClick={closeAddModal}
                className="p-1.5 rounded-lg text-fg-muted hover:text-fg hover:bg-surface-2 cursor-pointer"
              >
                <X className="w-4 h-4" />
              </button>
            </div>

            <div className="p-5 space-y-4 max-h-[75vh] overflow-y-auto">
              {pairErr && (
                <div className="rounded-lg bg-rose-500/12 border border-rose-500/35 px-3 py-1.5 text-xs text-rose-700 dark:text-rose-300">
                  {pairErr}
                </div>
              )}

              {/* Path 1: Brand-new / USB-C Stick */}
              <div className="rounded-xl border border-orange-500/30 bg-orange-500/6 p-4 space-y-3">
                <div className="flex items-center gap-2">
                  <div className="w-8 h-8 rounded-lg bg-orange-500/15 border border-orange-500/30 flex items-center justify-center text-orange-600 dark:text-orange-400">
                    <Usb className="w-4 h-4" />
                  </div>
                  <div>
                    <div className="text-xs font-bold text-fg">1. Plug in via USB-C (Recommended)</div>
                    <div className="text-[11px] text-fg-muted">
                      Works even on brand-new sticks without MatOS. Installs the firmware and pairs the stick with this
                      browser.
                    </div>
                  </div>
                </div>

                {!serialSupported() ? (
                  <div className="text-xs text-rose-700 dark:text-rose-300">
                    This browser has no Web Serial. Use Chrome or Edge on a desktop computer.
                  </div>
                ) : (
                  <>
                    {usbUnpaired && (
                      <button
                        type="button"
                        disabled={pairingId === usbUnpaired || installingUsb}
                        onClick={() => pairItem(usbUnpaired, () => c.pairOverUsb(usbUnpaired))}
                        className="w-full py-2 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white disabled:opacity-40 cursor-pointer inline-flex items-center justify-center gap-2"
                      >
                        <ShieldCheck className="w-3.5 h-3.5" />
                        {pairingId === usbUnpaired ? "Pairing…" : `Pair ${usbUnpaired} over USB-C (no PIN needed)`}
                      </button>
                    )}
                    <button
                      type="button"
                      disabled={installingUsb}
                      onClick={async () => {
                        setInstallingUsb(true);
                        setUsbInstallMsg(null);
                        try {
                          const res = await c.flashUsb({ resetSettings: false, provision: true });
                          setUsbInstallMsg({
                            ok: true,
                            text: res.provisioned
                              ? "MatOS installed and paired — ready to use!"
                              : "MatOS installed. Pair the stick once it has started.",
                          });
                          if (res.provisioned) window.setTimeout(() => closeAddModal(), 1200);
                        } catch (e) {
                          setUsbInstallMsg({ ok: false, text: errText(e) });
                        } finally {
                          setInstallingUsb(false);
                        }
                      }}
                      className="w-full py-2.5 rounded-xl text-xs font-bold bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400 text-white disabled:opacity-40 cursor-pointer inline-flex items-center justify-center gap-2"
                    >
                      {installingUsb && <Loader2 className="w-3.5 h-3.5 animate-spin" />}
                      {installingUsb
                        ? `Installing MatOS${c.flashProgress !== null ? ` (${c.flashProgress}%)` : ""}…`
                        : `Install ${c.isWeb ? "Latest " : ""}MatOS${matos?.latest_release_version && c.isWeb ? ` (v${matos.latest_release_version})` : ""} & Pair`}
                    </button>
                    {installingUsb && c.flashLogs.length > 0 && (
                      <div className="text-[10px] font-mono text-fg-muted truncate">{c.flashLogs[c.flashLogs.length - 1]}</div>
                    )}
                    <p className="text-[10px] text-fg-muted leading-snug">
                      The browser asks which serial port to use. If the stick does not show up, hold the power button on
                      its side for about 2 seconds until the green LED blinks (download mode), then try again.
                    </p>
                  </>
                )}

                {usbInstallMsg && (
                  <div
                    className={`rounded-xl px-3 py-2 text-xs border ${
                      usbInstallMsg.ok
                        ? "bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                        : "bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30"
                    }`}
                  >
                    {usbInstallMsg.text}
                  </div>
                )}
              </div>

              {/* Path 2: Pair an existing stick over Bluetooth (PIN) */}
              <div className="rounded-xl border border-border-subtle bg-surface-2/50 p-4 space-y-3">
                <div className="flex items-center gap-2">
                  <div className="w-8 h-8 rounded-lg bg-sky-500/15 border border-sky-500/30 flex items-center justify-center text-sky-600 dark:text-sky-400">
                    <Bluetooth className="w-4 h-4" />
                  </div>
                  <div>
                    <div className="text-xs font-bold text-fg">2. Pair over Bluetooth (PIN)</div>
                    <div className="text-[11px] text-fg-muted">
                      On the stick open <strong>Settings → Studio → Pairing</strong> and hold M5 to show the 4-digit PIN.
                    </div>
                  </div>
                </div>

                {!bluetoothSupported() ? (
                  <div className="text-xs text-rose-700 dark:text-rose-300">
                    This browser has no Web Bluetooth. Use Chrome or Edge.
                  </div>
                ) : bleUnpaired ? (
                  pinRow(bleUnpaired, bleUnpaired, "Bluetooth")
                ) : (
                  <button
                    type="button"
                    disabled={bleBusy}
                    onClick={() => runLink(c.connectBluetooth).then(() => setPairErr(null))}
                    className="w-full py-2 rounded-xl text-xs font-bold bg-sky-500 hover:bg-sky-600 text-white disabled:opacity-40 cursor-pointer inline-flex items-center justify-center gap-2"
                  >
                    {bleBusy ? <Loader2 className="w-3.5 h-3.5 animate-spin" /> : <BluetoothConnected className="w-3.5 h-3.5" />}
                    {bleUp ? `Connected to ${bleState.name} (already paired)` : bleBusy ? "Connecting…" : "Find stick over Bluetooth"}
                  </button>
                )}
                {linkError && <div className="text-xs text-rose-700 dark:text-rose-300">{linkError}</div>}
              </div>

              {/* Path 3: Wi-Fi pairing requests (local development) */}
              <div
                className={`rounded-xl border border-border-subtle bg-surface-2/50 p-4 space-y-3 ${c.isWeb ? "opacity-55" : ""}`}
                title={c.isWeb ? LOCAL_ONLY_HINT : undefined}
              >
                <div className="flex items-center gap-2">
                  <div className="w-8 h-8 rounded-lg bg-emerald-500/15 border border-emerald-500/30 flex items-center justify-center text-emerald-600 dark:text-emerald-400">
                    <Wifi className="w-4 h-4" />
                  </div>
                  <div>
                    <div className="text-xs font-bold text-fg">3. Pair over Wi-Fi (PIN)</div>
                    <div className="text-[11px] text-fg-muted">
                      {c.isWeb
                        ? `${LOCAL_ONLY_HINT}.`
                        : "Sticks on the same network that show a PIN appear here."}
                    </div>
                  </div>
                </div>
                {!c.isWeb &&
                  (pendingPairs.length === 0 ? (
                    <div className="text-xs text-fg-muted py-1">No Wi-Fi pairing requests yet.</div>
                  ) : (
                    <div className="space-y-2">{pendingPairs.map((p) => pinRow(p.id, p.name, `Wi-Fi ${p.ip}`))}</div>
                  ))}
              </div>
            </div>
          </div>
        </div>
      , document.body)}
    </>
  );
};
