import React, { useEffect, useState } from "react";
import {
  AlertTriangle,
  BatteryCharging,
  Check,
  ChevronDown,
  ChevronRight,
  Clock,
  CloudSun,
  Code2,
  Cpu,
  GitMerge,
  LayoutGrid,
  Loader2,
  Mic,
  RefreshCw,
  RotateCcw,
  Save,
  SlidersHorizontal,
  Sparkles,
  Wifi,
} from "lucide-react";
import {
  ALL_STICK_APPS,
  DeviceConfig,
  formatDurationCompact,
  getEnabledApps,
  getWifiList,
  parseRawJson,
  toRawJson,
} from "./settings/types";
import {
  ALL_KEYS,
  APPS_KEYS,
  CLOCKIFY_KEYS,
  CONFIG_KEY_LABELS,
  CONNECTIVITY_KEYS,
  DeviceConfigApi,
  MATTY_KEYS,
  POWER_DISPLAY_KEYS,
  WEATHER_KEYS,
  WISPR_KEYS,
} from "./settings/useDeviceConfig";
import { AppsSettings } from "./settings/AppsSettings";
import { PowerDisplaySettings } from "./settings/PowerDisplaySettings";
import { ConnectivitySettings } from "./settings/ConnectivitySettings";
import { ClockifySettings } from "./settings/ClockifySettings";
import { WeatherSettings } from "./settings/WeatherSettings";
import { WisprSettings } from "./settings/WisprSettings";
import { MattySettings, mattySummary } from "./settings/MattySettings";
import { IS_WEB, MIN_FW_VERSION } from "../companion/env";
import { compareSemver } from "../companion/version";
import { DeploySection, DeploySectionProps, getFirmwareSummary } from "./DeploySection";

export type SettingsTab = "apps" | "matty" | "power" | "connectivity" | "clockify" | "weather" | "wispr" | "firmware";

interface Props {
  dc: DeviceConfigApi; // shared with the tool cards (one config per stick)
  isPluggedIn?: boolean | null;
  batteryPct?: number | null;
  focusTab?: { tab: SettingsTab; seq: number } | null;
  firmwareProps?: Omit<DeploySectionProps, "embedded"> | null;
  /** Opens the Add Device dialog to pair the stick again. */
  onPairAgain?: () => void;
}

interface TabDef {
  id: SettingsTab;
  label: string;
  keys: (keyof DeviceConfig)[];
  icon: React.ComponentType<{ className?: string }>;
  accentText: string;
  accentBg: string;
  summary: (cfg: DeviceConfig) => string;
}

const TABS: TabDef[] = [
  {
    id: "apps",
    label: "Apps & Tools",
    keys: APPS_KEYS,
    icon: LayoutGrid,
    accentText: "text-indigo-600 dark:text-indigo-300",
    accentBg: "bg-indigo-500/12 border-indigo-500/35",
    summary: (c) => `${getEnabledApps(c).length}/${ALL_STICK_APPS.length} active`,
  },
  {
    id: "matty",
    label: "Matty on a Stick",
    keys: MATTY_KEYS,
    icon: Sparkles,
    accentText: "text-orange-600 dark:text-orange-300",
    accentBg: "bg-orange-500/12 border-orange-500/35",
    summary: mattySummary,
  },
  {
    id: "power",
    label: "Power & Display",
    keys: POWER_DISPLAY_KEYS,
    icon: BatteryCharging,
    accentText: "text-amber-600 dark:text-amber-300",
    accentBg: "bg-amber-500/12 border-amber-500/35",
    summary: (c) =>
      `Bat ${formatDurationCompact(c.display_off_bat_s ?? 60)}/${formatDurationCompact(c.auto_off_bat_s ?? 300)} · USB ${formatDurationCompact(c.display_off_usb_s ?? 300)}/${formatDurationCompact(c.auto_off_usb_s ?? 0)}`,
  },
  {
    id: "connectivity",
    label: "Connectivity",
    keys: CONNECTIVITY_KEYS,
    icon: Wifi,
    accentText: "text-emerald-600 dark:text-emerald-300",
    accentBg: "bg-emerald-500/12 border-emerald-500/35",
    summary: (c) => {
      const n = getWifiList(c).length;
      const w = (c.radio_wifi ?? true) ? "Wi-Fi" : "Wi-Fi off";
      const b = (c.radio_ble ?? true) ? "BLE" : "BLE off";
      return `${n} net${n === 1 ? "" : "s"} · ${w} · ${b}`;
    },
  },
  {
    id: "clockify",
    label: "Clockify",
    keys: CLOCKIFY_KEYS,
    icon: Clock,
    accentText: "text-sky-600 dark:text-sky-300",
    accentBg: "bg-sky-500/12 border-sky-500/35",
    summary: (c) => c.clockify_project_name || (c.clockify_api_key ? "Configured" : "Not configured"),
  },
  {
    id: "weather",
    label: "Weather",
    keys: WEATHER_KEYS,
    icon: CloudSun,
    accentText: "text-amber-600 dark:text-amber-300",
    accentBg: "bg-amber-500/12 border-amber-500/35",
    summary: (c) => c.weather_location || "Not set",
  },
  {
    id: "wispr",
    label: "Voice & Wispr",
    keys: WISPR_KEYS,
    icon: Mic,
    accentText: "text-violet-600 dark:text-violet-300",
    accentBg: "bg-violet-500/12 border-violet-500/35",
    summary: (c) => (c.wispr_enabled ? `ON · ${c.wispr_hotkey ?? "fn"}` : "OFF"),
  },
  {
    id: "firmware",
    label: "Firmware",
    keys: [],
    icon: Cpu,
    accentText: "text-orange-600 dark:text-orange-300",
    accentBg: "bg-orange-500/12 border-orange-500/35",
    summary: () => "Updates, USB Flash & Logs",
  },
];

/** Collapsible Live Settings: Apps & Tools, Power & Display, Connectivity, Tool Settings, and Firmware in one clean hub. */
export const DeviceConfigCard: React.FC<Props> = ({
  dc,
  onPairAgain,
  isPluggedIn = null,
  batteryPct = null,
  focusTab = null,
  firmwareProps = null,
}) => {
  const { cfg, selectedDevice } = dc;
  const [open, setOpen] = useState(true);
  const [activeTab, setActiveTab] = useState<SettingsTab>("apps");
  const [viewMode, setViewMode] = useState<"ui" | "raw">("ui");
  const [rawText, setRawText] = useState("");
  const [rawError, setRawError] = useState<string | null>(null);

  const fwSummary = firmwareProps
    ? getFirmwareSummary(firmwareProps.selectedDevice, firmwareProps.c.matos)
    : null;

  useEffect(() => {
    if (!focusTab) return;
    setOpen(true);
    setViewMode("ui");
    setActiveTab(focusTab.tab);
  }, [focusTab?.seq]);

  const totalDirtyCount = dc.dirtyCount(ALL_KEYS);
  const hasUnsaved = totalDirtyCount > 0;
  const saveState = dc.saveStates["all"] ?? "idle";
  const rawState = dc.saveStates["raw"] ?? "idle";

  // Cmd+S / Ctrl+S shortcut to save unsaved Live Settings immediately
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === "s") {
        if (viewMode === "ui" && hasUnsaved && dc.canSave && saveState !== "saving") {
          e.preventDefault();
          dc.saveDirty("all");
        }
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [viewMode, hasUnsaved, dc, saveState]);

  if (!cfg) {
    if (dc.errorMsg && !dc.syncing) {
      return (
        <section className="rounded-2xl border border-rose-500/30 bg-surface shadow-card p-5 flex items-center justify-between gap-3 text-xs">
          <span className="text-rose-700 dark:text-rose-300">
            {selectedDevice?.version && compareSemver(selectedDevice.version, MIN_FW_VERSION) < 0
              ? `${selectedDevice.name} runs MatOS ${selectedDevice.version}. Reading its settings needs MatOS ${MIN_FW_VERSION} or newer: install the update over USB-C first.`
              : `Could not load the settings from ${selectedDevice?.name || "the stick"}: ${dc.errorMsg}`}
          </span>
          <div className="flex items-center gap-2 shrink-0">
            {onPairAgain && (
              <button
                type="button"
                onClick={onPairAgain}
                className="px-3 py-1.5 rounded-lg font-semibold bg-emerald-500 hover:bg-emerald-600 text-white cursor-pointer"
              >
                Pair Again
              </button>
            )}
            <button
              type="button"
              onClick={() => void dc.pull(true, true)}
              className="px-3 py-1.5 rounded-lg font-semibold bg-surface-2 hover:bg-surface-3 text-fg border border-border-subtle cursor-pointer"
            >
              Retry
            </button>
          </div>
        </section>
      );
    }
    return (
      <section className="rounded-2xl border border-border-subtle bg-surface shadow-card p-5 flex items-center gap-2 text-xs text-fg-muted">
        <Loader2 className="w-4 h-4 animate-spin text-sky-500" />
        Loading live settings from {selectedDevice?.name || "device"}...
      </section>
    );
  }

  const handleSwitchMode = (mode: "ui" | "raw") => {
    if (mode === viewMode) return;
    if (mode === "raw") {
      setRawText(toRawJson(cfg));
      setRawError(null);
      setViewMode("raw");
      return;
    }
    try {
      dc.replaceCfg(parseRawJson(rawText, cfg));
      setRawError(null);
      setViewMode("ui");
    } catch (e) {
      setRawError(e instanceof Error ? e.message : String(e));
    }
  };

  const handleSaveRaw = () => {
    try {
      const parsed = parseRawJson(rawText, cfg);
      setRawError(null);
      dc.saveKeys("raw", ALL_KEYS, parsed);
    } catch (e) {
      setRawError(e instanceof Error ? e.message : String(e));
    }
  };

  const dirtyTabLabels = TABS.filter((t) => dc.isDirty(t.keys)).map((t) => t.label);

  return (
    <section className="rounded-2xl border border-border-subtle bg-surface overflow-hidden shadow-card">
      {/* Collapsible Header Bar */}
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
        className={`px-5 py-3.5 bg-surface-2/40 hover:bg-surface-2/65 transition-colors flex flex-col sm:flex-row sm:items-center justify-between gap-3 cursor-pointer select-none ${
          open ? "border-b border-border-subtle" : ""
        }`}
      >
        <div className="min-w-0 flex items-center gap-2.5">
          <div className="w-7 h-7 rounded-lg bg-sky-500/12 border border-sky-500/25 flex items-center justify-center text-sky-600 dark:text-sky-400 shrink-0">
            <SlidersHorizontal className="w-3.5 h-3.5" />
          </div>
          <div className="min-w-0">
            <div className="flex items-center gap-2 flex-wrap">
              <h3 className="text-sm font-bold text-fg">Settings</h3>
              {hasUnsaved ? (
                <span className="text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full bg-amber-500/15 text-amber-700 dark:text-amber-300 border border-amber-500/35">
                  {totalDirtyCount} unsaved {totalDirtyCount === 1 ? "change" : "changes"}
                </span>
              ) : dc.syncSource ? (
                <span className="text-[10px] font-mono px-2 py-0.5 rounded-full bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border border-emerald-500/30">
                  {dc.syncSource === "local" || dc.syncSource === "cache"
                    ? "Last known settings"
                    : `Synced (${dc.syncSource.toUpperCase()})`}
                </span>
              ) : null}
              {dc.conflict && (
                <span className="inline-flex items-center gap-1 text-[10px] font-mono font-bold px-2 py-0.5 rounded-full bg-amber-500/18 text-amber-800 dark:text-amber-200 border border-amber-500/45 animate-pulse">
                  <AlertTriangle className="w-2.5 h-2.5" />
                  Sync Conflict
                </span>
              )}
              {fwSummary?.isNewAvailable && (
                <button
                  type="button"
                  onClick={(e) => {
                    e.stopPropagation();
                    setOpen(true);
                    setViewMode("ui");
                    setActiveTab("firmware");
                  }}
                  className="inline-flex items-center gap-1 text-[10px] font-mono font-bold px-2 py-0.5 rounded-full bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/40 hover:bg-emerald-500/25 cursor-pointer"
                >
                  <Sparkles className="w-2.5 h-2.5" />
                  New firmware{fwSummary.latestVersion ? ` · v${fwSummary.latestVersion}` : ""}
                </button>
              )}
            </div>
            {open && (
              <p className="text-[11px] text-fg-muted mt-0.5">
                {dc.isEmulator
                  ? "Live emulator settings — only modified fields are pushed."
                  : IS_WEB
                  ? "Synced directly with your stick."
                  : "Synced directly with your stick and automatically used as your local build default."}
              </p>
            )}
          </div>
        </div>

        <div className="flex items-center gap-2 shrink-0" onClick={(e) => e.stopPropagation()}>
          {open && (
            <>
              <button
                type="button"
                onClick={() => dc.pull(true)}
                disabled={dc.syncing}
                title="Fetch latest settings from device"
                className="inline-flex items-center gap-1.5 px-2.5 py-1.5 rounded-xl bg-surface hover:bg-surface-2 text-fg-secondary hover:text-fg border border-border text-[11px] font-medium disabled:opacity-40 cursor-pointer"
              >
                <RefreshCw className={`w-3.5 h-3.5 ${dc.syncing ? "animate-spin" : ""}`} />
                <span className="hidden sm:inline">Refresh</span>
              </button>

              <div className="inline-flex items-center gap-0.5 p-0.5 rounded-xl bg-surface-2 border border-border-subtle">
                <button
                  type="button"
                  onClick={() => handleSwitchMode("ui")}
                  className={`inline-flex items-center gap-1 px-2.5 py-1 rounded-lg text-[11px] font-semibold cursor-pointer ${
                    viewMode === "ui" ? "bg-sky-500 text-white shadow-xs" : "text-fg-muted hover:text-fg"
                  }`}
                >
                  <SlidersHorizontal className="w-3 h-3" />
                  UI
                </button>
                <button
                  type="button"
                  onClick={() => handleSwitchMode("raw")}
                  className={`inline-flex items-center gap-1 px-2.5 py-1 rounded-lg text-[11px] font-mono font-semibold cursor-pointer ${
                    viewMode === "raw" ? "bg-orange-500 text-white shadow-xs" : "text-fg-muted hover:text-fg"
                  }`}
                >
                  <Code2 className="w-3 h-3" />
                  JSON
                </button>
              </div>
            </>
          )}

          <button
            type="button"
            onClick={() => setOpen((o) => !o)}
            className="p-1 rounded-lg text-fg-muted hover:text-fg hover:bg-surface-2 cursor-pointer"
            aria-label={open ? "Collapse Settings" : "Expand Settings"}
          >
            {open ? <ChevronDown className="w-4 h-4" /> : <ChevronRight className="w-4 h-4" />}
          </button>
        </div>
      </div>

      {/* Conflict Resolution Banner: shown ONLY if the stick's fingerprint genuinely changed while user has unsaved Companion edits */}
      {open && dc.conflict && (
        <div className="px-5 py-4 border-b border-amber-500/40 bg-amber-500/10 space-y-3">
          <div className="flex items-start gap-2.5">
            <AlertTriangle className="w-4 h-4 text-amber-600 dark:text-amber-400 shrink-0 mt-0.5" />
            <div className="min-w-0 space-y-1">
              <div className="text-xs font-bold text-amber-900 dark:text-amber-200">
                Settings changed on stick ({dc.conflict.remoteSource.toUpperCase()})
              </div>
              <p className="text-[11px] text-fg-secondary leading-relaxed">
                Your unsaved Companion edits were <strong>not overwritten</strong>. Choose how to merge:
              </p>
              <div className="flex flex-wrap gap-x-4 gap-y-1 text-[11px] font-mono pt-0.5">
                {dc.conflict.remoteChangedKeys.length > 0 && (
                  <span className="text-fg-muted">
                    Stick changed:{" "}
                    <strong className="text-fg">
                      {Array.from(new Set(dc.conflict.remoteChangedKeys.map((k) => CONFIG_KEY_LABELS[k]))).join(", ")}
                    </strong>
                  </span>
                )}
                <span className="text-fg-muted">
                  Your edits:{" "}
                  <strong className="text-amber-800 dark:text-amber-300">
                    {Array.from(new Set(dc.conflict.localChangedKeys.map((k) => CONFIG_KEY_LABELS[k]))).join(", ")}
                  </strong>
                </span>
              </div>
            </div>
          </div>

          <div className="flex flex-wrap items-center gap-2">
            {dc.conflict.overlappingKeys.length === 0 && (
              <button
                type="button"
                onClick={() => dc.resolveConflict("merge")}
                className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-bold bg-emerald-500 hover:bg-emerald-600 text-white shadow-xs cursor-pointer"
              >
                <GitMerge className="w-3.5 h-3.5" />
                Merge both (Recommended)
              </button>
            )}
            <button
              type="button"
              onClick={() => dc.resolveConflict("keep_local")}
              className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-bold bg-sky-500 hover:bg-sky-600 text-white shadow-xs cursor-pointer"
            >
              Keep my changes
            </button>
            <button
              type="button"
              onClick={() => dc.resolveConflict("use_remote")}
              className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border cursor-pointer"
            >
              Accept from stick
            </button>
          </div>
        </div>
      )}

      {/* Main Body */}
      {open && (viewMode === "raw" ? (
        <div className="p-5 space-y-3">
          <textarea
            value={rawText}
            onChange={(e) => {
              setRawText(e.target.value);
              setRawError(null);
            }}
            spellCheck={false}
            rows={20}
            className="w-full rounded-xl bg-input border border-border p-3.5 text-xs font-mono text-emerald-800 dark:text-emerald-200 focus:border-orange-500 focus:outline-none leading-relaxed"
          />
          {rawError && (
            <div className="rounded-xl bg-rose-500/12 border border-rose-500/35 px-3 py-2 text-xs text-rose-700 dark:text-rose-300 font-mono">
              Invalid JSON: {rawError}
            </div>
          )}
          <div className="flex flex-wrap items-center justify-between gap-2">
            <span className="text-[11px] text-fg-muted">
              {dc.isEmulator
                ? "Emulator-only live config."
                : IS_WEB
                ? "Saved JSON is written to the stick."
                : "Saved JSON is also stored as your local build default."}
            </span>
            <button
              type="button"
              disabled={rawState === "saving" || !dc.canSave}
              onClick={handleSaveRaw}
              className="inline-flex items-center gap-2 px-4 py-2 rounded-xl text-xs font-bold bg-sky-500 hover:bg-sky-600 dark:hover:bg-sky-400 text-white disabled:opacity-40 cursor-pointer"
            >
              {rawState === "saving" ? (
                <Loader2 className="w-3.5 h-3.5 animate-spin" />
              ) : rawState === "saved" ? (
                <Check className="w-3.5 h-3.5" />
              ) : (
                <Save className="w-3.5 h-3.5" />
              )}
              {rawState === "saving" ? "Saving..." : rawState === "saved" ? "Saved" : "Save JSON to Device"}
            </button>
          </div>
        </div>
      ) : (
        <>
          <div className="flex flex-col md:flex-row">
            {/* Category Navigation Rail */}
            <nav className="md:w-56 shrink-0 border-b md:border-b-0 md:border-r border-border-subtle bg-surface-2/40 p-2.5 flex md:flex-col gap-1.5 overflow-x-auto">
              {TABS.filter((tab) => tab.id !== "firmware" || Boolean(firmwareProps)).map((tab) => {
                const Icon = tab.icon;
                const active = activeTab === tab.id;
                const tabDirty = tab.keys.length > 0 && dc.isDirty(tab.keys);
                const isFwTab = tab.id === "firmware";
                const subText = isFwTab && fwSummary
                  ? fwSummary.deviceVersion
                    ? fwSummary.isLocalRebuild
                      ? `v${fwSummary.deviceVersion} (modified)`
                      : `v${fwSummary.deviceVersion}${fwSummary.isNewAvailable && fwSummary.latestVersion && fwSummary.latestVersion !== fwSummary.deviceVersion ? ` → v${fwSummary.latestVersion}` : ""}`
                    : "No firmware"
                  : tab.summary(cfg);
                return (
                  <button
                    key={tab.id}
                    type="button"
                    onClick={() => setActiveTab(tab.id)}
                    className={`group flex items-center md:items-start gap-2.5 px-3 py-2.5 rounded-xl border text-left transition-all cursor-pointer shrink-0 md:shrink md:w-full ${
                      active
                        ? `${tab.accentBg} text-fg shadow-xs`
                        : "bg-transparent border-transparent hover:bg-surface/80 hover:border-border-subtle text-fg-secondary"
                    }`}
                  >
                    <Icon
                      className={`w-4 h-4 shrink-0 md:mt-0.5 ${
                        active ? tab.accentText : "text-fg-faint group-hover:text-fg-secondary"
                      }`}
                    />
                    <div className="min-w-0 flex-1">
                      <div className="flex items-center justify-between gap-1.5">
                        <span className="text-xs font-semibold truncate">{tab.label}</span>
                        {isFwTab && fwSummary?.isNewAvailable ? (
                          <span className="text-[9px] font-mono font-bold px-1.5 py-0.2 rounded-full bg-emerald-500/18 text-emerald-700 dark:text-emerald-300 border border-emerald-500/40 shrink-0">
                            {fwSummary.isLocalRebuild ? "Modified" : "New"}
                          </span>
                        ) : tabDirty ? (
                          <span
                            title="Unsaved changes in this section"
                            className="w-2 h-2 rounded-full bg-amber-500 shadow-[0_0_8px_#f59e0b] shrink-0"
                          />
                        ) : null}
                      </div>
                      <div className="hidden md:block text-[10px] font-mono text-fg-muted truncate mt-0.5">
                        {subText}
                      </div>
                    </div>
                  </button>
                );
              })}
            </nav>

            {/* Active Category Content Pane */}
            <div className="flex-1 min-w-0 p-5">
              {activeTab === "apps" && <AppsSettings dc={dc} />}
              {activeTab === "matty" && <MattySettings dc={dc} />}
              {activeTab === "power" && (
                <PowerDisplaySettings
                  dc={dc}
                  isPluggedIn={isPluggedIn}
                  batteryPct={batteryPct}
                  onJumpToClockify={() => setActiveTab("clockify")}
                />
              )}
              {activeTab === "connectivity" && <ConnectivitySettings dc={dc} />}
              {activeTab === "clockify" && <ClockifySettings dc={dc} />}
              {activeTab === "weather" && <WeatherSettings dc={dc} />}
              {activeTab === "wispr" && <WisprSettings dc={dc} />}
              {activeTab === "firmware" && firmwareProps && (
                <DeploySection {...firmwareProps} embedded />
              )}
            </div>
          </div>

          {/* Unified Sticky Save Footer (hidden on Firmware tab unless other settings have unsaved edits) */}
          {(activeTab !== "firmware" || hasUnsaved) && (
          <div
            className={`px-5 py-3.5 border-t transition-colors flex flex-col sm:flex-row sm:items-center justify-between gap-3 ${
              hasUnsaved
                ? "bg-amber-500/10 border-amber-500/35"
                : saveState === "saved"
                ? "bg-emerald-500/10 border-emerald-500/35"
                : "bg-surface-2/45 border-border-subtle"
            }`}
          >
            <div className="flex flex-col sm:flex-row sm:items-center gap-2 sm:gap-4 min-w-0">
              {hasUnsaved ? (
                <div className="flex items-center gap-2 min-w-0">
                  <span className="w-2 h-2 rounded-full bg-amber-500 animate-pulse shrink-0" />
                  <span className="text-xs font-semibold text-amber-800 dark:text-amber-200 truncate">
                    {totalDirtyCount} unsaved {totalDirtyCount === 1 ? "change" : "changes"}
                    {dirtyTabLabels.length > 0 && (
                      <span className="font-normal text-amber-700/80 dark:text-amber-300/75">
                        {" "}
                        · {dirtyTabLabels.join(", ")}
                      </span>
                    )}
                  </span>
                </div>
              ) : saveState === "saved" ? (
                <div className="flex items-center gap-1.5 text-xs font-semibold text-emerald-700 dark:text-emerald-300">
                  <Check className="w-4 h-4" />
                  Saved to {selectedDevice?.name || "device"}
                  {!dc.isEmulator && !IS_WEB && (
                    <span className="font-normal text-emerald-700/80 dark:text-emerald-300/80">
                      · Build default updated
                    </span>
                  )}
                </div>
              ) : (
                <span className="text-xs text-fg-muted">
                  {dc.isEmulator
                    ? "All settings are in sync with the emulator."
                    : dc.canSave
                    ? "In sync with the stick."
                    : "Connect and pair the stick to change its settings."}
                </span>
              )}
            </div>

            <div className="flex items-center gap-2 shrink-0">
              {hasUnsaved && (
                <button
                  type="button"
                  disabled={saveState === "saving"}
                  onClick={() => dc.discard()}
                  className="inline-flex items-center gap-1.5 px-3 py-2 rounded-xl text-xs font-semibold bg-surface hover:bg-surface-2 text-fg-secondary border border-border disabled:opacity-40 cursor-pointer"
                >
                  <RotateCcw className="w-3.5 h-3.5" />
                  Discard
                </button>
              )}

              <button
                type="button"
                disabled={saveState === "saving" || !dc.canSave || !hasUnsaved}
                onClick={() => dc.saveDirty("all")}
                className={`inline-flex items-center gap-2 px-4 py-2 rounded-xl text-xs font-bold transition-all disabled:opacity-40 cursor-pointer ${
                  saveState === "saved"
                    ? "bg-emerald-500 text-white"
                    : hasUnsaved
                    ? "bg-sky-500 hover:bg-sky-600 dark:hover:bg-sky-400 text-white shadow-[0_6px_18px_rgba(14,165,233,0.28)]"
                    : "bg-surface-2 text-fg-faint border border-border-subtle"
                }`}
              >
                {saveState === "saving" ? (
                  <>
                    <Loader2 className="w-3.5 h-3.5 animate-spin" />
                    Saving...
                  </>
                ) : saveState === "saved" ? (
                  <>
                    <Check className="w-3.5 h-3.5" />
                    Saved
                  </>
                ) : (
                  <>
                    <Save className="w-3.5 h-3.5" />
                    {!dc.canSave
                      ? dc.isEmulator
                        ? "Start Emulator to Save"
                        : "Connect & Pair to Save"
                      : "Save to Device"}
                    {hasUnsaved && dc.canSave && (
                      <kbd className="hidden sm:inline-block ml-0.5 px-1.5 py-0.5 rounded bg-black/15 text-[10px] font-mono">
                        ⌘S
                      </kbd>
                    )}
                  </>
                )}
              </button>
            </div>
          </div>
          )}
        </>
      ))}

      {open && dc.errorMsg && (
        <div className="mx-5 mb-4 rounded-xl px-3.5 py-2 text-xs border bg-rose-500/12 text-rose-700 dark:text-rose-300 border-rose-500/35">
          {dc.errorMsg}
        </div>
      )}
    </section>
  );
};
