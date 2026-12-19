import React, { useState } from "react";
import {
  AlertTriangle,
  ArrowUpCircle,
  CheckCircle2,
  ExternalLink,
  Loader2,
  RefreshCw,
  ShieldAlert,
  Sparkles,
} from "lucide-react";
import type { CompanionController } from "../companion/useCompanion";
import type { CompatibilityResult } from "../companion/version";
import { DiscoveredDevice } from "../types";
import { describeUpdate, getFirmwareSummary, updatePath } from "./DeploySection";

interface Props {
  c: CompanionController;
  selectedDevice: DiscoveredDevice;
  compat: CompatibilityResult;
  onOpenFirmwareSettings: () => void;
}

/** Top banner directly under Device Selector: surfaces Firmware/Companion compatibility mismatches and available updates. */
export const UpdateStatusBanner: React.FC<Props> = ({ c, selectedDevice, compat, onOpenFirmwareSettings }) => {
  const [otaBusy, setOtaBusy] = useState(false);
  const [otaFeedback, setOtaFeedback] = useState<{ ok: boolean; text: string } | null>(null);

  const { matos, buildingMatos } = c;
  const fwSummary = getFirmwareSummary(selectedDevice, matos);
  const path = updatePath(c, selectedDevice);
  const canOta = path !== null;

  const handleOta = async () => {
    if (!canOta || otaBusy) return;
    setOtaBusy(true);
    setOtaFeedback(null);
    try {
      setOtaFeedback({ ok: true, text: describeUpdate(await c.updateDevice(selectedDevice.id)) });
    } catch (e) {
      setOtaFeedback({
        ok: false,
        text: e instanceof Error ? e.message : String(e),
      });
    } finally {
      setOtaBusy(false);
    }
  };

  // 1. INCOMPATIBLE: Firmware too old, too new, or missing -> prominent top alert; tools & settings are locked below!
  if (!compat.compatible) {
    const isTooNew = compat.status === "too_new";
    const isNoFw = compat.status === "no_firmware";
    const releaseUrl = c.isWeb ? null : "https://github.com/matthias-hausberger/matOS";

    return (
      <section
        className={`rounded-2xl border p-5 shadow-card space-y-3 ${
          isTooNew
            ? "border-rose-500/45 bg-rose-500/8 dark:bg-rose-950/30"
            : "border-amber-500/50 bg-amber-500/10 dark:bg-amber-950/30"
        }`}
      >
        <div className="flex flex-col sm:flex-row sm:items-start justify-between gap-4">
          <div className="flex items-start gap-3 min-w-0">
            <div
              className={`w-10 h-10 rounded-xl border flex items-center justify-center shrink-0 ${
                isTooNew
                  ? "bg-rose-500/15 border-rose-500/35 text-rose-600 dark:text-rose-300"
                  : "bg-amber-500/15 border-amber-500/35 text-amber-600 dark:text-amber-300"
              }`}
            >
              {isTooNew ? <ShieldAlert className="w-5 h-5" /> : <AlertTriangle className="w-5 h-5" />}
            </div>

            <div className="min-w-0 space-y-1">
              <div className="flex items-center gap-2 flex-wrap">
                <h3 className="text-sm font-bold text-fg">
                  {isTooNew
                    ? "Companion App Too Old (Version Mismatch)"
                    : isNoFw
                    ? "No Compatible MatOS Firmware Detected"
                    : "Firmware Mismatch — Stick Update Required"}
                </h3>
                <span className="text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full bg-surface text-fg-secondary border border-border">
                  Companion v{compat.companionVersion} · Stick {compat.deviceVersion ? `v${compat.deviceVersion}` : "unknown"}
                </span>
                <span className="text-[10px] font-mono px-2 py-0.5 rounded-full bg-surface-2 text-fg-muted border border-border-subtle">
                  Compatible: v{compat.minCompat} – v{compat.maxCompat}
                </span>
              </div>

              <p className="text-xs text-fg-secondary leading-relaxed">
                {isTooNew ? (
                  <>
                    <strong>{selectedDevice.name}</strong> is running newer firmware (<strong>v{compat.deviceVersion}</strong>) that is not yet supported by this Companion version. Tools &amp; Settings are locked to prevent accidental overwrites.
                  </>
                ) : isNoFw ? (
                  <>
                    No compatible MatOS firmware was found on <strong>{selectedDevice.name}</strong> (requires <strong>v{compat.minCompat}+</strong>). Install the latest firmware below via USB-C — Tools &amp; Settings will unlock automatically afterward.
                  </>
                ) : (
                  <>
                    <strong>{selectedDevice.name}</strong> is running <strong>v{compat.deviceVersion}</strong>; this Companion app requires at least <strong>v{compat.minCompat}</strong>. Tools &amp; Settings are locked until the stick is updated to prevent accidental overwrites.
                  </>
                )}
              </p>
            </div>
          </div>

          <div className="flex items-center gap-2 shrink-0">
            {isTooNew ? (
              releaseUrl ? (
                <a
                  href={releaseUrl}
                  target="_blank"
                  rel="noreferrer"
                  className="inline-flex items-center gap-1.5 px-3.5 py-2 rounded-xl text-xs font-bold bg-rose-500 hover:bg-rose-600 text-white shadow-xs"
                >
                  <ExternalLink className="w-3.5 h-3.5" />
                  Pull latest Companion
                </a>
              ) : (
                <button
                  type="button"
                  onClick={() => window.location.reload()}
                  className="inline-flex items-center gap-1.5 px-3.5 py-2 rounded-xl text-xs font-bold bg-rose-500 hover:bg-rose-600 text-white shadow-xs cursor-pointer"
                >
                  <RefreshCw className="w-3.5 h-3.5" />
                  Reload Companion
                </button>
              )
            ) : canOta && !isNoFw ? (
              <button
                type="button"
                disabled={otaBusy || buildingMatos}
                onClick={handleOta}
                className="inline-flex items-center gap-1.5 px-4 py-2 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white disabled:opacity-45 shadow-xs cursor-pointer"
              >
                {otaBusy || buildingMatos ? (
                  <Loader2 className="w-3.5 h-3.5 animate-spin" />
                ) : (
                  <ArrowUpCircle className="w-3.5 h-3.5" />
                )}
                {otaBusy ? "Updating…" : `Update to v${fwSummary.latestVersion || compat.minCompat}`}
              </button>
            ) : null}
          </div>
        </div>

        {!isTooNew && !isNoFw && path === "ble" && (
          <div className="rounded-xl px-3.5 py-2 text-xs bg-sky-500/10 text-sky-700 dark:text-sky-300 border border-sky-500/30">
            Connected over Bluetooth — the stick first tries to download the update over Wi-Fi and falls back to Bluetooth
            if that fails. Keep this tab open until it is done.
          </div>
        )}

        {otaFeedback && (
          <div
            className={`rounded-xl px-3.5 py-2 text-xs flex items-center gap-2 border ${
              otaFeedback.ok
                ? "bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                : "bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30"
            }`}
          >
            {otaFeedback.ok && <CheckCircle2 className="w-3.5 h-3.5 shrink-0" />}
            <span>{otaFeedback.text}</span>
          </div>
        )}
      </section>
    );
  }

  // 2. COMPATIBLE + NEWER UPDATE AVAILABLE in active channel -> clean top Update Banner
  if (fwSummary.isNewAvailable) {
    return (
      <section className="rounded-2xl border border-emerald-500/40 bg-emerald-500/8 dark:bg-emerald-950/25 px-5 py-3.5 shadow-card space-y-2.5">
        <div className="flex flex-col sm:flex-row sm:items-center justify-between gap-3">
          <div className="flex items-center gap-3 min-w-0">
            <div className="w-8 h-8 rounded-xl bg-emerald-500/15 border border-emerald-500/30 flex items-center justify-center text-emerald-600 dark:text-emerald-400 shrink-0">
              <Sparkles className="w-4 h-4" />
            </div>
            <div className="min-w-0">
              <div className="flex items-center gap-2 flex-wrap">
                <span className="text-xs font-bold text-fg">
                  {fwSummary.isLocalRebuild ? "Local Firmware Changes" : "Firmware Update Available"}
                </span>
                <span className="text-[11px] font-mono font-semibold text-emerald-700 dark:text-emerald-300">
                  {fwSummary.isLocalRebuild
                    ? `v${fwSummary.deviceVersion} (local changes)`
                    : `v${fwSummary.deviceVersion} → v${fwSummary.latestVersion}`}
                </span>
                {fwSummary.channelLabel !== "stable" && (
                  <span className="text-[9px] font-mono font-bold uppercase px-1.5 py-0.5 rounded bg-amber-500/15 text-amber-800 dark:text-amber-200 border border-amber-500/35">
                    {fwSummary.channelLabel}
                  </span>
                )}
                <span className="text-[10px] font-mono text-fg-muted">
                  · Compatible with Companion v{compat.companionVersion}
                </span>
              </div>
            </div>
          </div>

          <div className="flex items-center gap-2 shrink-0">
            <button
              type="button"
              onClick={onOpenFirmwareSettings}
              className="px-3 py-1.5 rounded-xl text-xs font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border cursor-pointer"
            >
              Details
            </button>
            {canOta && (
              <button
                type="button"
                disabled={otaBusy || buildingMatos}
                onClick={handleOta}
                className="inline-flex items-center gap-1.5 px-3.5 py-1.5 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white disabled:opacity-45 shadow-xs cursor-pointer"
              >
                {otaBusy || buildingMatos ? (
                  <Loader2 className="w-3.5 h-3.5 animate-spin" />
                ) : (
                  <ArrowUpCircle className="w-3.5 h-3.5" />
                )}
                {otaBusy ? "Updating…" : fwSummary.isLocalRebuild ? "Rebuild & Update" : "Update"}
              </button>
            )}
          </div>
        </div>

        {path === "ble" && otaBusy && (
          <div className="rounded-xl px-3.5 py-2 text-xs bg-sky-500/10 text-sky-700 dark:text-sky-300 border border-sky-500/30">
            Updating over Bluetooth — keep this tab open until the stick restarts.
          </div>
        )}

        {otaFeedback && (
          <div
            className={`rounded-xl px-3.5 py-2 text-xs flex items-center gap-2 border ${
              otaFeedback.ok
                ? "bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                : "bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/30"
            }`}
          >
            {otaFeedback.ok && <CheckCircle2 className="w-3.5 h-3.5 shrink-0" />}
            <span>{otaFeedback.text}</span>
          </div>
        )}
      </section>
    );
  }

  return null;
};
