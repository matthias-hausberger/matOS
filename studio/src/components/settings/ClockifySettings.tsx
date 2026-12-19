import React, { useState } from "react";
import {
  Clock,
  Eye,
  EyeOff,
  KeyRound,
  RefreshCw,
} from "lucide-react";
import { DeviceConfigApi } from "./useDeviceConfig";
import { ClockifyWorkspace } from "./types";
import { ToggleRow } from "./controls";
import { discoverClockify } from "../../companion/webApis";

const MERGE_PRESETS = [0, 5, 10, 15, 30];

export const ClockifySettings: React.FC<{ dc: DeviceConfigApi }> = ({ dc }) => {
  const cfg = dc.cfg!;
  const update = dc.update;
  const [workspaces, setWorkspaces] = useState<ClockifyWorkspace[]>([]);
  const [userName, setUserName] = useState<string>("");
  const [discovering, setDiscovering] = useState(false);
  const [showKey, setShowKey] = useState(false);

  const handleDiscover = async () => {
    if (!cfg.clockify_api_key.trim()) return;
    setDiscovering(true);
    dc.setErrorMsg(null);
    try {
      const data = await discoverClockify(cfg.clockify_api_key);
      setUserName(data.user_name || "");
      const wsList: ClockifyWorkspace[] = data.workspaces || [];
      setWorkspaces(wsList);
      const chosenWs =
        wsList.find((w) => w.id === cfg.clockify_workspace_id) ||
        wsList.find((w) => w.id === data.active_workspace) ||
        wsList[0];
      const chosenPrj =
        chosenWs?.projects.find((p) => p.id === cfg.clockify_project_id) ||
        chosenWs?.projects[0];
      update({
        clockify_user_id: data.user_id || cfg.clockify_user_id,
        clockify_workspace_id: chosenWs?.id || "",
        clockify_project_id: chosenPrj?.id || "",
        clockify_project_name: chosenPrj?.name || "No Project",
      });
    } catch (e) {
      dc.setErrorMsg(e instanceof Error ? e.message : String(e));
    } finally {
      setDiscovering(false);
    }
  };

  const activeWs = workspaces.find((w) => w.id === cfg.clockify_workspace_id);
  const mergeMin = cfg.clockify_merge_min ?? 5;

  return (
    <div className="space-y-4">
      <div>
        <h4 className="text-xs font-bold uppercase tracking-wider text-fg-muted">
          Clockify Time Tracking
        </h4>
        <p className="text-xs text-fg-muted mt-0.5">
          Configure your Clockify API credentials, default project, and tilt-timer behavior.
        </p>
      </div>

      {/* Credentials & Default Entry */}
      <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3.5">
        <div className="flex items-center justify-between gap-2">
          <span className="text-xs font-bold text-sky-600 dark:text-sky-300 inline-flex items-center gap-1.5">
            <Clock className="w-3.5 h-3.5" />
            Account &amp; Default Entry
          </span>
          {userName && (
            <span className="text-[10px] font-mono px-2 py-0.5 rounded-full bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border border-emerald-500/30">
              {userName}
            </span>
          )}
        </div>

        <div className="space-y-1">
          <label className="block text-[11px] text-fg-muted">Clockify API Key</label>
          <div className="flex gap-2">
            <div className="relative flex-1">
              <KeyRound className="w-3.5 h-3.5 text-fg-faint absolute left-2.5 top-1/2 -translate-y-1/2" />
              <input
                type={showKey ? "text" : "password"}
                value={cfg.clockify_api_key}
                onChange={(e) => update({ clockify_api_key: e.target.value })}
                placeholder="Clockify Profile → API Key"
                className="w-full pl-8 pr-8 py-1.5 rounded-xl bg-input border border-border text-xs font-mono text-fg placeholder:text-fg-faint focus:border-sky-500 focus:outline-none"
              />
              <button
                type="button"
                onClick={() => setShowKey((s) => !s)}
                title={showKey ? "Hide API key" : "Show API key"}
                className="absolute right-2.5 top-1/2 -translate-y-1/2 text-fg-faint hover:text-fg cursor-pointer"
              >
                {showKey ? <EyeOff className="w-3.5 h-3.5" /> : <Eye className="w-3.5 h-3.5" />}
              </button>
            </div>
            <button
              type="button"
              disabled={discovering || !cfg.clockify_api_key.trim()}
              onClick={handleDiscover}
              className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-semibold bg-sky-500/12 hover:bg-sky-500/20 text-sky-700 dark:text-sky-300 border border-sky-500/30 disabled:opacity-40 cursor-pointer shrink-0"
            >
              <RefreshCw className={`w-3.5 h-3.5 ${discovering ? "animate-spin" : ""}`} />
              Load Workspaces
            </button>
          </div>
        </div>

        {workspaces.length > 0 && (
          <div className="grid grid-cols-1 sm:grid-cols-2 gap-2.5">
            <div>
              <label className="block text-[11px] text-fg-muted mb-1">Workspace</label>
              <select
                value={cfg.clockify_workspace_id}
                onChange={(e) => {
                  const ws = workspaces.find((w) => w.id === e.target.value);
                  const first = ws?.projects[0];
                  update({
                    clockify_workspace_id: e.target.value,
                    clockify_project_id: first?.id || "",
                    clockify_project_name: first?.name || "No Project",
                  });
                }}
                className="w-full px-2.5 py-1.5 rounded-xl bg-input border border-border text-xs text-fg focus:border-sky-500 focus:outline-none"
              >
                {workspaces.map((w) => (
                  <option key={w.id} value={w.id}>
                    {w.name}
                  </option>
                ))}
              </select>
            </div>
            <div>
              <label className="block text-[11px] text-fg-muted mb-1">Default Project</label>
              <select
                value={cfg.clockify_project_id}
                onChange={(e) => {
                  const p = activeWs?.projects.find((x) => x.id === e.target.value);
                  update({
                    clockify_project_id: e.target.value,
                    clockify_project_name: p?.name || "No Project",
                  });
                }}
                className="w-full px-2.5 py-1.5 rounded-xl bg-input border border-border text-xs text-fg focus:border-sky-500 focus:outline-none"
              >
                <option value="">No Project</option>
                {(activeWs?.projects || []).map((p) => (
                  <option key={p.id} value={p.id}>
                    {p.name}
                  </option>
                ))}
              </select>
            </div>
          </div>
        )}

        <div className="grid grid-cols-1 sm:grid-cols-2 gap-2.5">
          <div>
            <label className="block text-[11px] text-fg-muted mb-1">Display Name on Stick</label>
            <input
              type="text"
              value={cfg.clockify_project_name}
              onChange={(e) => update({ clockify_project_name: e.target.value })}
              className="w-full px-2.5 py-1.5 rounded-xl bg-input border border-border text-xs text-fg focus:border-sky-500 focus:outline-none"
            />
          </div>
          <div>
            <label className="block text-[11px] text-fg-muted mb-1">Default Description</label>
            <input
              type="text"
              value={cfg.clockify_description}
              onChange={(e) => update({ clockify_description: e.target.value })}
              className="w-full px-2.5 py-1.5 rounded-xl bg-input border border-border text-xs text-fg focus:border-sky-500 focus:outline-none"
            />
          </div>
        </div>
      </div>

      {/* Timer Behavior */}
      <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3.5">
        <div className="space-y-2 pt-1">
          <div className="flex items-baseline justify-between gap-2">
            <div>
              <div className="text-xs font-semibold text-fg">Resume Previous Entry (Pause Merge)</div>
              <div className="text-[11px] text-fg-muted">
                Continue the previous time entry if the pause is shorter than N min (pause duration is not counted).
              </div>
            </div>
            <span className="text-[11px] font-mono font-semibold text-sky-600 dark:text-sky-300 shrink-0">
              {mergeMin === 0 ? "Off" : `${mergeMin} min`}
            </span>
          </div>

          <div className="flex flex-wrap items-center gap-1.5">
            {MERGE_PRESETS.map((m) => {
              const active = mergeMin === m;
              return (
                <button
                  key={m}
                  type="button"
                  onClick={() => update({ clockify_merge_min: m })}
                  className={`px-2.5 py-1 rounded-lg text-[11px] font-mono font-semibold border transition-all cursor-pointer ${
                    active
                      ? "bg-sky-500 text-white border-sky-500 shadow-sm"
                      : "bg-surface text-fg-secondary border-border-subtle hover:border-border-strong hover:text-fg"
                  }`}
                >
                  {m === 0 ? "Off" : `${m}m`}
                </button>
              );
            })}
            <div className="inline-flex items-center gap-1.5 ml-1">
              <input
                type="number"
                min={0}
                max={60}
                value={mergeMin}
                onChange={(e) =>
                  update({ clockify_merge_min: Math.max(0, Math.min(60, Math.round(Number(e.target.value) || 0))) })
                }
                className="w-16 px-2 py-1 rounded-lg bg-input border border-border text-xs font-mono text-fg focus:border-sky-500 focus:outline-none"
              />
              <span className="text-[10px] font-mono text-fg-muted">min</span>
            </div>
          </div>
        </div>
      </div>
    </div>
  );
};
