import React, { useEffect, useRef, useState } from "react";
import {
  AlertTriangle,
  ArrowUpCircle,
  CheckCircle2,
  ChevronDown,
  ChevronRight,
  ExternalLink,
  Loader2,
  RadioTower,
  RefreshCw,
  Rocket,
  Sparkles,
  Terminal,
  Trash2,
  Usb,
} from "lucide-react";
import { serialSupported } from "../companion/env";
import { useSerialLines } from "../companion/hooks";
import type { CompanionController, UpdateResult } from "../companion/useCompanion";
import { isRemoteChannel, needsChange } from "../companion/releases";
import { compareSemver, normVer } from "../companion/version";
import { DiscoveredDevice, MatosStatus, ReleaseChannel } from "../types";

export interface DeploySectionProps {
  c: CompanionController;
  selectedDevice: DiscoveredDevice;
  embedded?: boolean;
  defaultOpen?: boolean;
  /** Switches the update channel (saved on the stick too, when it is connected). */
  onChannelChange?: (ch: ReleaseChannel) => Promise<void>;
}

const CHANNELS: { id: ReleaseChannel; label: string; desc: string }[] = [
  { id: "stable", label: "Stable", desc: "Releases only" },
  { id: "beta", label: "Beta", desc: "Also beta and release candidates" },
  { id: "alpha", label: "Alpha", desc: "Every build, including alpha" },
];
const LOCAL_CHANNEL = { id: "local" as ReleaseChannel, label: "Local", desc: "Build from this repo (local development)" };

export function getFirmwareSummary(
  selectedDevice: DiscoveredDevice | null,
  matos: MatosStatus | null
): {
  deviceVersion: string;
  latestVersion: string;
  hasFirmware: boolean;
  isNewAvailable: boolean;
  isLocalRebuild: boolean;
  channelLabel: string;
} {
  const useLocal = Boolean(matos?.use_local_build);
  const deviceVersion = normVer(selectedDevice?.version);
  const latestVersion = normVer(
    useLocal
      ? matos?.source_version || matos?.built_version
      : matos?.latest_release_version || matos?.built_version
  );
  const hasFirmware = Boolean(deviceVersion);
  const channel = matos?.release_channel;
  // Remote channels: also offer the channel's build when the stick runs a less stable one (e.g. beta -> stable)
  const isVersionDiff = Boolean(
    latestVersion &&
      deviceVersion &&
      (isRemoteChannel(channel) && !useLocal
        ? needsChange(latestVersion, deviceVersion, channel)
        : compareSemver(deviceVersion, latestVersion) < 0)
  );
  const isLocalRebuild = Boolean(useLocal && matos?.source_dirty && !isVersionDiff);
  return {
    deviceVersion,
    latestVersion,
    hasFirmware,
    isNewAvailable: Boolean(isVersionDiff || isLocalRebuild),
    isLocalRebuild,
    channelLabel: matos?.release_channel || (useLocal ? "local" : "stable"),
  };
}

/** Whether "Update" can run for this stick right now, and how. */
export function updatePath(c: CompanionController, d: DiscoveredDevice): "usb" | "ble" | "wifi" | null {
  if (d.kind === "emulator") return null;
  if (c.isUsbFor(d.id)) return "usb";
  if (!d.paired) return null;
  if (c.isBleFor(d.id) && c.bleState.hasOta) return "ble";
  if (!c.isWeb && d.ip && d.transports.includes("wifi")) return "wifi";
  return null;
}

export function describeUpdate(res: UpdateResult): string {
  if (res.transport === "usb") return `Installed v${res.version} over USB-C. The stick restarts now.`;
  if (res.transport === "ble") return `v${res.version} was sent over Bluetooth. The stick installs it and restarts.`;
  return `The stick is downloading v${res.version} over Wi-Fi. Progress is shown on the stick; it restarts when done.`;
}

const errText = (e: unknown) => (e instanceof Error ? e.message : String(e));

export const DeploySection: React.FC<DeploySectionProps> = ({
  c,
  selectedDevice,
  embedded = false,
  defaultOpen = false,
  onChannelChange,
}) => {
  const { matos } = c;
  const isEmulator = selectedDevice.kind === "emulator";
  const summary = getFirmwareSummary(selectedDevice, matos);
  const { deviceVersion, latestVersion, isNewAvailable, isLocalRebuild } = summary;
  const hasFirmware = isEmulator || summary.hasFirmware;
  const path = updatePath(c, selectedDevice);
  const usbHere = c.isUsbFor(selectedDevice.id);
  const [serialLines, clearSerialLines] = useSerialLines();

  // Collapsed by default if the selected device already has a firmware; expanded when blank/no firmware or mismatch/embedded
  const [open, setOpen] = useState(embedded || defaultOpen || !hasFirmware);
  const prevDevIdRef = useRef<string>(selectedDevice.id);

  const [flashing, setFlashing] = useState(false);
  const [resetSettings, setResetSettings] = useState(false);
  const [flashResult, setFlashResult] = useState<{ ok: boolean; text: string } | null>(null);
  const [checking, setChecking] = useState(false);
  const [updating, setUpdating] = useState(false);
  const [otaResult, setOtaResult] = useState<{ ok: boolean; msg: string } | null>(null);
  const [forgetting, setForgetting] = useState(false);
  const [switching, setSwitching] = useState(false);
  const [channelError, setChannelError] = useState<string | null>(null);
  // A new version on the stick means the update finished: drop the "downloading / sent" note
  useEffect(() => {
    setOtaResult(null);
  }, [deviceVersion]);
  const channels = c.isWeb || !matos?.idf_installed ? CHANNELS : [LOCAL_CHANNEL, ...CHANNELS];
  const currentChannel = summary.channelLabel as ReleaseChannel;

  const checkUpdates = async () => {
    setChecking(true);
    try {
      await c.checkForUpdates();
    } finally {
      setChecking(false);
    }
  };

  const switchChannel = async (ch: ReleaseChannel) => {
    if (ch === currentChannel || switching) return;
    setSwitching(true);
    setChannelError(null);
    try {
      await (onChannelChange ? onChannelChange(ch) : c.setChannel(ch));
      await c.checkForUpdates();
    } catch (e) {
      setChannelError(errText(e));
    } finally {
      setSwitching(false);
    }
  };

  useEffect(() => {
    if (prevDevIdRef.current !== selectedDevice.id) {
      prevDevIdRef.current = selectedDevice.id;
      setOpen(embedded || defaultOpen || !hasFirmware);
      setFlashResult(null);
      setOtaResult(null);
    }
  }, [selectedDevice.id, hasFirmware, embedded, defaultOpen]);

  const flashLogRef = useRef<HTMLDivElement | null>(null);
  const otaLogRef = useRef<HTMLDivElement | null>(null);
  const usbLogRef = useRef<HTMLDivElement | null>(null);

  useEffect(() => {
    if (flashLogRef.current) flashLogRef.current.scrollTop = flashLogRef.current.scrollHeight;
  }, [c.flashLogs, open]);
  useEffect(() => {
    if (otaLogRef.current) otaLogRef.current.scrollTop = otaLogRef.current.scrollHeight;
  }, [c.otaLogs, open]);
  useEffect(() => {
    if (usbLogRef.current) usbLogRef.current.scrollTop = usbLogRef.current.scrollHeight;
  }, [serialLines, open]);

  const busy = flashing || updating || c.buildingMatos;

  const handleUpdate = async () => {
    if (!path || busy) return;
    setOpen(true);
    setUpdating(true);
    setOtaResult(null);
    try {
      setOtaResult({ ok: true, msg: describeUpdate(await c.updateDevice(selectedDevice.id)) });
    } catch (e) {
      setOtaResult({ ok: false, msg: errText(e) });
    } finally {
      setUpdating(false);
    }
  };

  const handleFlash = async () => {
    if (busy) return;
    setFlashing(true);
    setFlashResult(null);
    try {
      const res = await c.flashUsb({ resetSettings, provision: false });
      setFlashResult({
        ok: true,
        text: res.preservedSettings
          ? "Flashed successfully — existing settings (Wi-Fi, pairing and API keys) were kept."
          : "Flashed successfully — the stick was reset to default settings.",
      });
      if (resetSettings) setResetSettings(false);
    } catch (e) {
      setFlashResult({ ok: false, text: errText(e) });
    } finally {
      setFlashing(false);
    }
  };

  const updateLabel =
    path === "usb"
      ? "Update over USB-C"
      : path === "ble"
      ? "Update over Bluetooth"
      : path === "wifi"
      ? "Update over Wi-Fi"
      : "Update";

  const bodyContent = (
    <div className={embedded ? "space-y-4" : "p-5 space-y-4"}>
      {embedded && (
        <div className="flex flex-wrap items-center justify-between gap-2 pb-1">
          <div className="flex items-center gap-2 flex-wrap">
            <h4 className="text-sm font-bold text-fg">Firmware</h4>
            {deviceVersion ? (
              <span className="text-[11px] font-mono font-semibold px-2 py-0.5 rounded-full bg-surface-2 text-fg-secondary border border-border">
                Installed: v{deviceVersion}
              </span>
            ) : (
              <span className="text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full bg-amber-500/15 text-amber-700 dark:text-amber-300 border border-amber-500/35">
                No firmware detected
              </span>
            )}
            {isNewAvailable && (
              <span className="inline-flex items-center gap-1 text-[10px] font-mono font-bold px-2 py-0.5 rounded-full bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/40">
                <Sparkles className="w-2.5 h-2.5" />
                {isLocalRebuild ? "Modified" : "New"}
                {latestVersion ? ` · v${latestVersion}` : ""}
              </span>
            )}
          </div>
          <span className="text-[11px] font-mono text-fg-muted">
            Channel: <strong className="text-fg-secondary capitalize">{summary.channelLabel}</strong>
          </span>
        </div>
      )}

      {/* 1. Wireless update (Bluetooth / Wi-Fi) */}
      {!isEmulator && (
        <div className="rounded-xl bg-surface-2/55 border border-border-subtle p-4 space-y-3">
          <div className="flex flex-col sm:flex-row sm:items-center justify-between gap-3">
            <div className="flex items-center gap-2.5 min-w-0">
              <div className="w-8 h-8 rounded-lg bg-emerald-500/12 border border-emerald-500/25 flex items-center justify-center text-emerald-600 dark:text-emerald-400 shrink-0">
                <RadioTower className="w-4 h-4" />
              </div>
              <div className="min-w-0">
                <div className="text-xs font-bold text-fg flex items-center gap-2 flex-wrap">
                  <span>Update</span>
                  {!c.isWeb && (
                    <span
                      className={`text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full border ${
                        matos?.build_needed
                          ? "bg-amber-500/12 text-amber-700 dark:text-amber-300 border-amber-500/35"
                          : matos?.ota_ready
                          ? "bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border-emerald-500/35"
                          : "bg-surface text-fg-muted border-border-subtle"
                      }`}
                    >
                      {matos?.build_needed
                        ? `Builds first (${matos.change_reason})`
                        : matos?.ota_ready
                        ? `v${matos.built_version || matos.source_version} (#${matos.ota_sha})`
                        : "Not built yet"}
                    </span>
                  )}
                </div>
                <p className="text-[11px] text-fg-muted mt-0.5">
                  Channel: <strong className="text-fg-secondary capitalize">{summary.channelLabel}</strong> · Stick{" "}
                  {deviceVersion ? `v${deviceVersion}` : "—"}
                  {isNewAvailable || !deviceVersion ? ` → v${latestVersion || "?"}` : " · up to date"}
                </p>
              </div>
            </div>

            <div className="flex items-center gap-2 shrink-0 flex-wrap">
              <button
                type="button"
                disabled={checking || switching}
                onClick={checkUpdates}
                title={`Look for the newest MatOS release in the ${currentChannel} channel`}
                className="inline-flex items-center gap-1.5 px-2.5 py-2 rounded-xl text-[11px] font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-40 cursor-pointer"
              >
                <RefreshCw className={`w-3.5 h-3.5 ${checking ? "animate-spin" : ""}`} />
                Check for Updates
              </button>
              {c.isWeb && c.latestRelease && (
                <a
                  href={c.latestRelease.html_url}
                  target="_blank"
                  rel="noreferrer"
                  className="inline-flex items-center gap-1.5 px-2.5 py-2 rounded-xl text-[11px] font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border"
                >
                  <ExternalLink className="w-3.5 h-3.5" />
                  Release notes
                </a>
              )}
              <button
                type="button"
                disabled={!path || busy}
                onClick={handleUpdate}
                title={path ? undefined : "Pair the stick and connect it over Bluetooth or USB-C first"}
                className={
                  isNewAvailable || !deviceVersion
                    ? "inline-flex items-center justify-center gap-1.5 px-3.5 py-2 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 dark:hover:bg-emerald-400 text-white disabled:opacity-40 shadow-xs cursor-pointer"
                    : "inline-flex items-center justify-center gap-1.5 px-2.5 py-2 rounded-xl text-[11px] font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-40 cursor-pointer"
                }
              >
                {updating || c.buildingMatos ? (
                  <Loader2 className="w-3.5 h-3.5 animate-spin" />
                ) : (
                  <ArrowUpCircle className="w-3.5 h-3.5" />
                )}
                {updating
                  ? "Updating…"
                  : isNewAvailable && latestVersion
                  ? `${updateLabel} → v${latestVersion}`
                  : deviceVersion
                  ? updateLabel.replace("Update", "Reinstall")
                  : updateLabel}
              </button>
            </div>
          </div>

          <div className="space-y-1.5">
            <div className="text-[11px] font-semibold text-fg-secondary">Update channel</div>
            <div className={`grid gap-1.5 ${channels.length === 4 ? "grid-cols-2 sm:grid-cols-4" : "grid-cols-3"}`}>
              {channels.map((ch) => {
                const active = currentChannel === ch.id;
                return (
                  <button
                    key={ch.id}
                    type="button"
                    disabled={switching}
                    onClick={() => switchChannel(ch.id)}
                    className={`text-left rounded-xl px-3 py-2 border transition-colors cursor-pointer disabled:opacity-60 ${
                      active ? "bg-sky-500/10 border-sky-500/45" : "bg-surface border-border hover:bg-surface-2"
                    }`}
                  >
                    <div className="text-xs font-bold text-fg flex items-center gap-1.5">
                      {ch.label}
                      {active && switching && <Loader2 className="w-3 h-3 animate-spin text-sky-500" />}
                    </div>
                    <div className="text-[10px] text-fg-muted leading-snug">{ch.desc}</div>
                  </button>
                );
              })}
            </div>
            <p className="text-[11px] text-fg-muted leading-snug">
              {currentChannel === "local"
                ? "Local builds are served by this computer only; the stick's own setting stays unchanged."
                : "Saved on the stick while it is connected, so its Software Update uses the same channel even without a Companion."}
            </p>
            {channelError && (
              <div className="rounded-xl px-3.5 py-2 text-xs border bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30">
                {channelError}
              </div>
            )}
          </div>

          {path === "ble" && (
            <div className="rounded-xl px-3.5 py-2 text-xs bg-sky-500/10 text-sky-700 dark:text-sky-300 border border-sky-500/30">
              If the stick is already on Wi-Fi it downloads the update itself; otherwise this tab sends it over
              Bluetooth (~1–2 min). Keep this tab open until it is done.
            </div>
          )}

          {c.releasesError && c.isWeb && (
            <div className="rounded-xl px-3.5 py-2 text-xs border bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30">
              {c.releasesError}
            </div>
          )}

          {otaResult && (
            <div
              className={`rounded-xl px-3.5 py-2 text-xs flex items-center gap-2 border ${
                otaResult.ok
                  ? "bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                  : "bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30"
              }`}
            >
              {otaResult.ok && <CheckCircle2 className="w-3.5 h-3.5 shrink-0" />}
              <span>{otaResult.msg}</span>
            </div>
          )}

          <p className="text-[11px] text-fg-muted leading-snug">
            On the stick: <strong className="text-fg-secondary">Settings → Studio → Software Update</strong>. It goes
            through this Companion when connected over Bluetooth, and straight to GitHub over Wi-Fi otherwise.
          </p>

          <div className="space-y-1.5">
            <div className="flex items-center justify-between text-[11px] text-fg-muted">
              <span className="font-semibold text-fg-secondary">Update log</span>
              {c.otaLogs.length > 0 && (
                <button
                  type="button"
                  onClick={c.clearOtaLogs}
                  className="text-[10px] text-fg-muted hover:text-fg underline cursor-pointer"
                >
                  Clear
                </button>
              )}
            </div>
            <div
              ref={otaLogRef}
              className="h-32 overflow-y-auto rounded-lg bg-terminal border border-border-subtle p-2.5 font-mono text-[11px] text-fg-secondary space-y-0.5"
            >
              {c.otaLogs.length === 0 ? (
                <div className="text-fg-faint">No update activity yet.</div>
              ) : (
                c.otaLogs.map((l, i) => (
                  <div key={i} className="break-all">
                    {l}
                  </div>
                ))
              )}
            </div>
          </div>
        </div>
      )}

      {/* 2. USB-C flash (esptool-js over Web Serial) */}
      {!isEmulator && (
        <div className="rounded-xl bg-surface-2/55 border border-border-subtle p-4 space-y-3.5">
          <div className="flex items-center justify-between gap-2 flex-wrap">
            <div className="flex items-center gap-2.5">
              <div className="w-8 h-8 rounded-lg bg-orange-500/12 border border-orange-500/25 flex items-center justify-center text-orange-600 dark:text-orange-400 shrink-0">
                <Usb className="w-4 h-4" />
              </div>
              <div>
                <div className="text-xs font-bold text-fg">Install over USB-C</div>
                <div className="text-[11px] text-fg-muted">
                  {usbHere
                    ? "Connected over USB-C."
                    : "Plug the stick in; the browser asks which serial port to use."}
                </div>
              </div>
            </div>
          </div>

          {!serialSupported() ? (
            <div className="rounded-xl px-3 py-2 text-xs bg-rose-500/10 text-rose-700 dark:text-rose-300 border border-rose-500/30">
              This browser has no Web Serial. Use Chrome or Edge on a desktop computer.
            </div>
          ) : (
            <>
              <div className="space-y-2">
                <label className="flex items-start gap-2.5 rounded-xl bg-surface border border-border-subtle px-3 py-2.5 cursor-pointer select-none">
                  <input
                    type="checkbox"
                    checked={resetSettings}
                    onChange={(e) => setResetSettings(e.target.checked)}
                    disabled={busy}
                    className="mt-0.5 rounded border-border accent-rose-500 cursor-pointer"
                  />
                  <div className="text-xs leading-snug">
                    <div className="font-semibold text-fg">Reset to default settings</div>
                    <div className="text-[11px] text-fg-muted mt-0.5">
                      By default, USB-C installs keep the stick's settings (Wi-Fi, pairing and API keys).
                    </div>
                  </div>
                </label>

                {resetSettings && (
                  <div className="rounded-xl px-3.5 py-2.5 text-xs bg-amber-500/12 text-amber-800 dark:text-amber-200 border border-amber-500/35 flex items-start gap-2.5">
                    <AlertTriangle className="w-4 h-4 text-amber-600 dark:text-amber-400 shrink-0 mt-0.5" />
                    <div>
                      <span className="font-bold">Warning:</span> All settings on the stick (Wi-Fi, pairing, Clockify API
                      key and device settings) are erased.
                    </div>
                  </div>
                )}
              </div>

              <button
                type="button"
                disabled={busy}
                onClick={handleFlash}
                className={`w-full py-2.5 rounded-xl text-xs font-bold text-white disabled:opacity-40 shadow-sm transition-colors cursor-pointer ${
                  resetSettings
                    ? "bg-rose-600 hover:bg-rose-700 dark:hover:bg-rose-500"
                    : "bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400"
                }`}
              >
                {flashing
                  ? c.flashProgress !== null
                    ? `Flashing… ${c.flashProgress}%`
                    : "Preparing…"
                  : resetSettings
                  ? "Install & Reset to Default Settings"
                  : !hasFirmware
                  ? `Install MatOS${latestVersion ? ` v${latestVersion}` : ""} over USB-C`
                  : "Install Update over USB-C"}
              </button>

              {flashing && c.flashProgress !== null && (
                <div className="h-1.5 rounded-full bg-surface overflow-hidden border border-border-subtle">
                  <div className="h-full bg-orange-500 transition-all" style={{ width: `${c.flashProgress}%` }} />
                </div>
              )}

              {flashResult && (
                <div
                  className={`rounded-xl px-3.5 py-2 text-xs font-medium border ${
                    flashResult.ok
                      ? "bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                      : "bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30"
                  }`}
                >
                  {flashResult.text}
                </div>
              )}

              {c.flashLogs.length > 0 && (
                <div
                  ref={flashLogRef}
                  className="h-40 overflow-y-auto rounded-lg bg-terminal border border-border-subtle p-2.5 font-mono text-[11px] text-fg-secondary space-y-0.5"
                >
                  {c.flashLogs.map((l, i) => (
                    <div key={i} className="break-all">
                      {l}
                    </div>
                  ))}
                </div>
              )}
            </>
          )}
        </div>
      )}

      {/* 3. USB-C device log */}
      <div className="rounded-xl bg-surface-2/55 border border-border-subtle p-4 space-y-1.5">
        <div className="flex items-center justify-between text-[11px] text-fg-muted">
          <span className="font-semibold text-fg-secondary inline-flex items-center gap-1.5">
            <Terminal className="w-3.5 h-3.5 text-fg-muted" />
            USB-C Device Log
          </span>
          <div className="flex items-center gap-3">
            {!isEmulator && !usbHere && serialSupported() && (
              <button
                type="button"
                onClick={() => c.connectUsb().catch(() => {})}
                className="text-[10px] text-sky-600 dark:text-sky-400 hover:underline cursor-pointer"
              >
                Connect
              </button>
            )}
            {usbHere && serialLines.length > 0 && (
              <button
                type="button"
                onClick={clearSerialLines}
                className="text-[10px] text-fg-muted hover:text-fg underline cursor-pointer"
              >
                Clear
              </button>
            )}
          </div>
        </div>
        <div
          ref={usbLogRef}
          className="h-44 overflow-y-auto rounded-lg bg-terminal border border-border-subtle p-2.5 font-mono text-[11px] text-fg-secondary space-y-0.5"
        >
          {!usbHere || serialLines.length === 0 ? (
            <div className="text-fg-faint">
              {usbHere
                ? "Waiting for logs from this stick…"
                : isEmulator
                ? "Emulator: logs are in the Serial Monitor (Develop tab). USB-C logs only exist for real sticks."
                : "This stick is not connected over USB-C — connect it to see its log."}
            </div>
          ) : (
            serialLines.map((l, i) => (
              <div key={i} className="break-all">
                [{new Date(l.ts).toLocaleTimeString("en-GB")}] {l.line}
              </div>
            ))
          )}
        </div>
      </div>

      {/* 4. Device details & Forget device */}
      {!isEmulator && (
        <>
          <div className="grid grid-cols-2 sm:grid-cols-4 gap-2 text-[11px] font-mono">
            <div className="rounded-lg bg-surface-2/60 border border-border-subtle px-3 py-2">
              <div className="text-[10px] text-fg-muted">DEVICE ID</div>
              <div className="text-fg truncate">{selectedDevice.id}</div>
            </div>
            <div className="rounded-lg bg-surface-2/60 border border-border-subtle px-3 py-2">
              <div className="text-[10px] text-fg-muted">WI-FI IP</div>
              <div className="text-fg truncate">{selectedDevice.ip || "—"}</div>
            </div>
            <div className="rounded-lg bg-surface-2/60 border border-border-subtle px-3 py-2">
              <div className="text-[10px] text-fg-muted">LINK</div>
              <div className="text-fg truncate">{selectedDevice.transports.join(" · ") || "—"}</div>
            </div>
            <div className="rounded-lg bg-surface-2/60 border border-border-subtle px-3 py-2">
              <div className="text-[10px] text-fg-muted">STATUS</div>
              <div className={selectedDevice.paired ? "text-emerald-600 dark:text-emerald-300" : "text-fg-muted"}>
                {selectedDevice.paired ? "Paired" : "Unpaired"}
              </div>
            </div>
          </div>

          <div className="rounded-xl bg-rose-500/8 dark:bg-rose-950/25 border border-rose-500/30 p-3.5 flex flex-col sm:flex-row sm:items-center justify-between gap-3">
            <div className="space-y-0.5">
              <div className="text-xs font-bold text-rose-700 dark:text-rose-200">
                Forget device ({selectedDevice.name})
              </div>
              <p className="text-[11px] text-fg-muted leading-snug">
                Deletes the pairing token and cached settings in this browser and disconnects the stick. Pair it again to
                use it here.
              </p>
            </div>
            <button
              type="button"
              disabled={forgetting}
              onClick={async () => {
                setForgetting(true);
                try {
                  await c.forget(selectedDevice.id);
                } finally {
                  setForgetting(false);
                }
              }}
              className="inline-flex items-center justify-center gap-1.5 px-4 py-2 rounded-xl text-xs font-bold bg-rose-500 hover:bg-rose-600 dark:hover:bg-rose-400 text-white disabled:opacity-40 cursor-pointer shrink-0"
            >
              <Trash2 className="w-3.5 h-3.5" />
              {forgetting ? "Forgetting…" : "Forget Device"}
            </button>
          </div>
        </>
      )}
    </div>
  );

  if (embedded) {
    return bodyContent;
  }

  return (
    <section className="rounded-2xl border border-border-subtle bg-surface overflow-hidden shadow-card">
      <div
        role="button"
        tabIndex={0}
        onClick={() => setOpen((o) => !o)}
        onKeyDown={(e) => {
          if (e.key === "Enter" || e.key === " ") {
            e.preventDefault();
            setOpen((o) => !o);
          }
        }}
        className={`px-5 py-3.5 bg-surface-2/40 hover:bg-surface-2/65 transition-colors flex flex-wrap items-center justify-between gap-2.5 cursor-pointer select-none ${
          open ? "border-b border-border-subtle" : ""
        }`}
      >
        <div className="flex items-center gap-2.5 min-w-0 flex-wrap">
          <div className="w-7 h-7 rounded-lg bg-orange-500/12 border border-orange-500/25 flex items-center justify-center text-orange-600 dark:text-orange-400 shrink-0">
            <Rocket className="w-3.5 h-3.5" />
          </div>
          <h3 className="text-sm font-bold text-fg">Firmware</h3>

          {deviceVersion ? (
            <span className="text-[11px] font-mono font-semibold px-2 py-0.5 rounded-full bg-surface text-fg-secondary border border-border">
              v{deviceVersion}
            </span>
          ) : (
            <span className="text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full bg-amber-500/15 text-amber-700 dark:text-amber-300 border border-amber-500/35">
              No firmware detected
            </span>
          )}

          {isNewAvailable && (
            <span className="inline-flex items-center gap-1 text-[10px] font-mono font-bold px-2 py-0.5 rounded-full bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/40">
              <Sparkles className="w-2.5 h-2.5" />
              {isLocalRebuild ? "Modified" : "New"}
              {latestVersion ? ` · v${latestVersion}` : ""}
              {matos?.latest_release_channel &&
                matos.latest_release_channel !== "stable" &&
                matos.latest_release_channel !== "local" && (
                  <span className="uppercase px-1 py-0.2 rounded bg-amber-500/20 text-amber-800 dark:text-amber-200 text-[9px]">
                    {matos.latest_release_channel}
                  </span>
                )}
            </span>
          )}
        </div>

        <div className="flex items-center gap-2 shrink-0" onClick={(e) => e.stopPropagation()}>
          {path && isNewAvailable && (
            <button
              type="button"
              disabled={busy}
              onClick={handleUpdate}
              className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-[11px] font-bold bg-emerald-500 hover:bg-emerald-600 dark:hover:bg-emerald-400 text-white shadow-xs disabled:opacity-45 cursor-pointer"
            >
              {updating || c.buildingMatos ? (
                <Loader2 className="w-3.5 h-3.5 animate-spin" />
              ) : (
                <ArrowUpCircle className="w-3.5 h-3.5" />
              )}
              {updating ? "Updating…" : updateLabel}
            </button>
          )}

          <button
            type="button"
            onClick={() => setOpen((o) => !o)}
            className="p-1 rounded-lg text-fg-muted hover:text-fg hover:bg-surface-2 cursor-pointer"
            aria-label={open ? "Collapse Firmware" : "Expand Firmware"}
          >
            {open ? <ChevronDown className="w-4 h-4" /> : <ChevronRight className="w-4 h-4" />}
          </button>
        </div>
      </div>

      {open && bodyContent}
    </section>
  );
};
