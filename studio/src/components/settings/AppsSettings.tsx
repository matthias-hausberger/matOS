import React, { useState } from "react";
import { ArrowDown, ArrowUp, Check, Clock, CloudSun, Compass, Gamepad2, GripVertical, Loader2, Mic, Radio, Sparkles, Timer } from "lucide-react";
import { DeviceConfigApi } from "./useDeviceConfig";
import { getEnabledApps, StickAppId } from "./types";

interface Props {
  dc: DeviceConfigApi;
}

interface AppDef {
  id: StickAppId;
  label: string;
  desc: string;
  icon: React.ComponentType<{ className?: string }>;
  accent: string;
}

const APPS: AppDef[] = [
  {
    id: "clockify",
    label: "Clockify",
    desc: "One-button time tracker on the stick",
    icon: Clock,
    accent: "text-sky-600 dark:text-sky-400",
  },
  {
    id: "weather",
    label: "Weather",
    desc: "Local forecast & live Weather card",
    icon: CloudSun,
    accent: "text-amber-600 dark:text-amber-400",
  },
  {
    id: "mic_ptt",
    label: "Push-to-Talk",
    desc: "Microphone streaming & Wispr Flow",
    icon: Mic,
    accent: "text-rose-600 dark:text-rose-400",
  },
  {
    id: "imu",
    label: "Horizon",
    desc: "3D level & orientation view",
    icon: Compass,
    accent: "text-violet-600 dark:text-violet-400",
  },
  {
    id: "walkie",
    label: "Walkie-Talkie",
    desc: "Direct ESP-NOW voice & beep (CH 1–8)",
    icon: Radio,
    accent: "text-teal-600 dark:text-teal-400",
  },
  {
    id: "games",
    label: "Games",
    desc: "Built-in mini games",
    icon: Gamepad2,
    accent: "text-emerald-600 dark:text-emerald-400",
  },
  {
    id: "pomodoro",
    label: "Pomodoro",
    desc: "Focus timer: on its side = work, laid flat or upright = break",
    icon: Timer,
    accent: "text-red-600 dark:text-red-400",
  },
  {
    id: "matty",
    label: "Matty on a Stick",
    desc: "Virtual pet that lives in the stick: reacts to tilt, shaking, treats and the time of day (works fully offline)",
    icon: Sparkles,
    accent: "text-orange-500 dark:text-orange-300",
  },
];

/** Settings -> Apps & Tools tab: toggle which tools appear on this stick and in Companion. */
export const AppsSettings: React.FC<Props> = ({ dc }) => {
  if (!dc.cfg) return null;
  const enabled = getEnabledApps(dc.cfg);
  const saveState = dc.saveStates["apps"] ?? "idle";
  const [dragId, setDragId] = useState<StickAppId | null>(null);
  const [overId, setOverId] = useState<StickAppId | null>(null);

  const apply = (next: StickAppId[]) => {
    if (!dc.cfg) return;
    const nextCfg = { ...dc.cfg, enabled_apps: next };
    dc.update({ enabled_apps: next });
    if (dc.canSave) {
      dc.saveKeys("apps", ["enabled_apps"], nextCfg);
    }
  };

  // The order of enabled_apps is the order of the cards on the stick
  const moveApp = (id: StickAppId, toIndex: number) => {
    const cur = getEnabledApps(dc.cfg);
    const from = cur.indexOf(id);
    if (from < 0 || toIndex < 0 || toIndex >= cur.length || from === toIndex) return;
    const next = cur.filter((x) => x !== id);
    next.splice(toIndex, 0, id);
    apply(next);
  };

  const toggleApp = (id: StickAppId) => {
    const cur = getEnabledApps(dc.cfg);
    apply(cur.includes(id) ? cur.filter((x) => x !== id) : [...cur, id]);
  };

  const ordered: AppDef[] = [
    ...enabled.map((id) => APPS.find((a) => a.id === id)).filter((a): a is AppDef => Boolean(a)),
    ...APPS.filter((a) => !enabled.includes(a.id)),
  ];

  return (
    <div className="space-y-4">
      <div className="flex items-start justify-between gap-3">
        <div>
          <h4 className="text-sm font-bold text-fg">Apps &amp; Tools on this Stick</h4>
          <p className="text-xs text-fg-muted mt-0.5">
            Choose which apps appear on this stick and drag active apps (or use the arrows) to set their order on the stick. Disabled apps are hidden immediately (Settings always remains accessible and last).
          </p>
        </div>

        <div className="shrink-0 pt-0.5">
          {saveState === "saving" ? (
            <span className="inline-flex items-center gap-1 text-[11px] font-mono text-sky-600 dark:text-sky-400">
              <Loader2 className="w-3.5 h-3.5 animate-spin" />
              Syncing…
            </span>
          ) : saveState === "saved" ? (
            <span className="inline-flex items-center gap-1 text-[11px] font-mono text-emerald-600 dark:text-emerald-400">
              <Check className="w-3.5 h-3.5" />
              Updated
            </span>
          ) : (
            <span className="text-[11px] font-mono text-fg-muted">
              {enabled.length}/{APPS.length} active
            </span>
          )}
        </div>
      </div>

      <div className="grid grid-cols-1 gap-2">
        {ordered.map((app) => {
          const Icon = app.icon;
          const idx = enabled.indexOf(app.id);
          const on = idx >= 0;
          return (
            <div
              key={app.id}
              draggable={on}
              onDragStart={() => setDragId(app.id)}
              onDragOver={(e) => {
                if (on && dragId && dragId !== app.id) {
                  e.preventDefault();
                  setOverId(app.id);
                }
              }}
              onDrop={(e) => {
                e.preventDefault();
                if (dragId && on) moveApp(dragId, idx);
                setDragId(null);
                setOverId(null);
              }}
              onDragEnd={() => {
                setDragId(null);
                setOverId(null);
              }}
              className={`rounded-xl p-3 border flex items-center justify-between gap-3 transition-all ${
                on ? "bg-surface-2/75 border-border-strong shadow-xs" : "bg-surface-2/25 border-border-subtle opacity-60"
              } ${overId === app.id ? "ring-2 ring-orange-400/60" : ""} ${dragId === app.id ? "opacity-40" : ""}`}
            >
              <div className="flex items-center gap-3 min-w-0">
                <div className="w-5 flex justify-center shrink-0">
                  {on ? (
                    <GripVertical className="w-4 h-4 text-fg-faint cursor-grab" />
                  ) : null}
                </div>
                <div
                  className={`w-8 h-8 rounded-lg flex items-center justify-center border shrink-0 ${
                    on ? "bg-surface border-border-subtle" : "bg-surface/50 border-transparent"
                  }`}
                >
                  <Icon className={`w-4 h-4 ${on ? app.accent : "text-fg-faint"}`} />
                </div>
                <div className="min-w-0">
                  <div className="text-xs font-bold text-fg truncate">
                    {on ? `${idx + 1}. ` : ""}
                    {app.label}
                  </div>
                  <div className="text-[11px] text-fg-muted truncate">{app.desc}</div>
                </div>
              </div>

              <div className="flex items-center gap-2 shrink-0">
                {on && (
                  <>
                    <button
                      type="button"
                      aria-label={`Move ${app.label} up`}
                      disabled={idx === 0}
                      onClick={() => moveApp(app.id, idx - 1)}
                      className="p-1 rounded-md text-fg-muted hover:text-fg hover:bg-surface-3 disabled:opacity-30 cursor-pointer"
                    >
                      <ArrowUp className="w-4 h-4" />
                    </button>
                    <button
                      type="button"
                      aria-label={`Move ${app.label} down`}
                      disabled={idx === enabled.length - 1}
                      onClick={() => moveApp(app.id, idx + 1)}
                      className="p-1 rounded-md text-fg-muted hover:text-fg hover:bg-surface-3 disabled:opacity-30 cursor-pointer"
                    >
                      <ArrowDown className="w-4 h-4" />
                    </button>
                  </>
                )}
                <button
                  type="button"
                  aria-label={`${on ? "Disable" : "Enable"} ${app.label}`}
                  onClick={() => toggleApp(app.id)}
                  className={`w-9 h-5 rounded-full transition-colors p-0.5 flex items-center cursor-pointer ${
                    on ? "bg-emerald-500 justify-end" : "bg-surface-3 border border-border justify-start"
                  }`}
                >
                  <span className="w-4 h-4 rounded-full bg-white shadow-xs block" />
                </button>
              </div>
            </div>
          );
        })}
      </div>
    </div>
  );
};
