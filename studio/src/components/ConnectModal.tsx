import React, { useEffect, useState } from "react";
import { createPortal } from "react-dom";
import { Bluetooth, Loader2, Usb, Wifi, X } from "lucide-react";
import type { CompanionController } from "../companion/useCompanion";
import { bluetoothSupported, LOCAL_ONLY_HINT, serialSupported } from "../companion/env";
import { DiscoveredDevice } from "../types";

interface Props {
  c: CompanionController;
  device: DiscoveredDevice;
  onClose: () => void;
}

type LinkKind = "ble" | "usb" | "wifi";

const errText = (e: unknown) => (e instanceof Error ? e.message : String(e));

/** Per-stick connection picker: Bluetooth, USB-C or (local development) Wi-Fi. Nothing connects on its own. */
export const ConnectModal: React.FC<Props> = ({ c, device, onClose }) => {
  const { bleState, serialState } = c;
  const [busy, setBusy] = useState<LinkKind | null>(null);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (e.key === "Escape") onClose();
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [onClose]);

  const bleUp = c.isBleFor(device.id);
  const bleBusy = bleState.name === device.id && (bleState.status === "connecting" || bleState.status === "reconnecting");
  const otherBle = bleState.status === "connected" && bleState.name !== device.id ? bleState.name : null;
  const usbUp = c.isUsbFor(device.id);
  const otherUsb = !usbUp && serialState.status !== "idle";
  const wifiUp = c.isWifiFor(device.id);
  const wifiSeen = c.wifiReachable(device.id);

  const run = async (kind: LinkKind, fn: () => Promise<void> | void) => {
    setBusy(kind);
    setError(null);
    try {
      await fn();
      c.selectDevice(device.id);
    } catch (e) {
      setError(errText(e));
    } finally {
      setBusy(null);
    }
  };

  const row = (opts: {
    kind: LinkKind;
    icon: React.ReactNode;
    title: string;
    detail: string;
    connected: boolean;
    disabled: boolean;
    spinning?: boolean;
    onConnect: () => Promise<void> | void;
    onDisconnect: () => Promise<void> | void;
  }) => (
    <div
      key={opts.kind}
      className={`rounded-xl border px-4 py-3 flex items-center justify-between gap-3 ${
        opts.connected ? "border-emerald-500/45 bg-emerald-500/8" : "border-border bg-surface"
      } ${opts.disabled && !opts.connected ? "opacity-60" : ""}`}
    >
      <div className="flex items-start gap-3 min-w-0">
        <div className="w-9 h-9 rounded-xl bg-surface-2 border border-border-subtle flex items-center justify-center shrink-0">
          {opts.icon}
        </div>
        <div className="min-w-0">
          <div className="text-xs font-bold text-fg flex items-center gap-2">
            {opts.title}
            {opts.connected && (
              <span className="text-[10px] font-semibold px-1.5 py-0.5 rounded-md bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/35">
                Connected
              </span>
            )}
          </div>
          <div className="text-[11px] text-fg-muted leading-relaxed">{opts.detail}</div>
        </div>
      </div>
      <button
        type="button"
        disabled={(opts.disabled && !opts.connected) || busy !== null || opts.spinning}
        onClick={() => run(opts.kind, opts.connected ? opts.onDisconnect : opts.onConnect)}
        className={`shrink-0 inline-flex items-center gap-1.5 px-3.5 py-2 rounded-xl text-xs font-bold border disabled:opacity-45 cursor-pointer ${
          opts.connected
            ? "bg-surface hover:bg-surface-2 text-fg-secondary border-border"
            : "bg-sky-500 hover:bg-sky-600 text-white border-sky-500"
        }`}
      >
        {(busy === opts.kind || opts.spinning) && <Loader2 className="w-3.5 h-3.5 animate-spin" />}
        {opts.connected ? "Disconnect" : busy === opts.kind || opts.spinning ? "Connecting…" : "Connect"}
      </button>
    </div>
  );

  return createPortal(
    <div
      className="fixed inset-0 z-50 flex items-center justify-center bg-slate-950/55 dark:bg-black/70 backdrop-blur-sm p-4"
      onMouseDown={(e) => {
        if (e.target === e.currentTarget) onClose();
      }}
    >
      <div className="w-full max-w-md rounded-2xl border border-border bg-surface shadow-popover overflow-hidden">
        <div className="px-5 py-4 border-b border-border-subtle bg-surface-2/50 flex items-center justify-between">
          <div>
            <h3 className="text-sm font-bold text-fg">Connect {device.name}</h3>
            <p className="text-xs text-fg-muted">Choose how this browser talks to the stick.</p>
          </div>
          <button
            type="button"
            onClick={onClose}
            className="p-1.5 rounded-lg text-fg-muted hover:text-fg hover:bg-surface-2 cursor-pointer"
          >
            <X className="w-4 h-4" />
          </button>
        </div>

        <div className="p-5 space-y-2.5">
          {error && (
            <div className="rounded-lg bg-rose-500/12 border border-rose-500/35 px-3 py-1.5 text-xs text-rose-700 dark:text-rose-300">
              {error}
            </div>
          )}

          {row({
            kind: "ble",
            icon: <Bluetooth className="w-4 h-4 text-sky-500" />,
            title: "Bluetooth",
            detail: !bluetoothSupported()
              ? "This browser has no Web Bluetooth. Use Chrome or Edge."
              : otherBle
              ? `Connecting disconnects ${otherBle} (one Bluetooth stick at a time).`
              : "The stick must be switched on and nearby. Keep this tab in the foreground.",
            connected: bleUp,
            disabled: !bluetoothSupported(),
            spinning: bleBusy,
            onConnect: () => c.connectBluetooth(device.id === "usb-stick" ? undefined : device.id),
            onDisconnect: () => c.disconnectBluetooth(),
          })}

          {row({
            kind: "usb",
            icon: <Usb className="w-4 h-4 text-amber-500" />,
            title: "USB-C",
            detail: !serialSupported()
              ? "This browser has no Web Serial. Use Chrome or Edge."
              : otherUsb
              ? "Another USB-C stick is connected. Connecting replaces it."
              : "Plug the stick in with a USB-C data cable, then choose its port in the browser's list.",
            connected: usbUp,
            disabled: !serialSupported() || serialState.status === "flashing",
            onConnect: async () => {
              if (otherUsb) await c.disconnectUsb();
              await c.connectUsb();
            },
            onDisconnect: () => c.disconnectUsb(),
          })}

          {row({
            kind: "wifi",
            icon: <Wifi className="w-4 h-4 text-emerald-500" />,
            title: "Wi-Fi",
            detail: c.isWeb
              ? `${LOCAL_ONLY_HINT}.`
              : wifiSeen
              ? `Seen on the local network${device.ip ? ` at ${device.ip}` : ""}.`
              : "Not seen on the local network. The stick must be on the same Wi-Fi as this computer.",
            connected: wifiUp,
            disabled: c.isWeb || !wifiSeen,
            onConnect: () => c.connectWifi(device.id),
            onDisconnect: () => c.disconnectWifi(device.id),
          })}
        </div>
      </div>
    </div>,
    document.body
  );
};
