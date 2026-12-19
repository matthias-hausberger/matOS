import React from "react";
import { CheckCircle2, Clock, FolderKanban, Settings2, SunMedium, TimerReset } from "lucide-react";
import { DeviceConfig } from "./settings/types";

interface Props {
  cfg: DeviceConfig;
  onOpenSettings: () => void;
}

/** Dedicated Clockify tool card: displays active tracking defaults & links directly to Clockify Settings. */
export const ClockifyCard: React.FC<Props> = ({ cfg, onOpenSettings }) => {
  const configured = Boolean(cfg.clockify_api_key?.trim());
  const mergeMin = cfg.clockify_merge_min ?? 5;

  return (
    <section className="rounded-2xl border border-border-subtle bg-surface shadow-card p-5 flex flex-col justify-between gap-4">
      <div className="space-y-4">
        <div className="flex items-center justify-between gap-2">
          <div className="flex items-center gap-2.5 min-w-0">
            <div className="w-9 h-9 rounded-xl bg-sky-500/12 border border-sky-500/25 flex items-center justify-center text-sky-600 dark:text-sky-400 shrink-0">
              <Clock className="w-4 h-4" />
            </div>
            <div className="min-w-0">
              <h3 className="text-sm font-bold text-fg truncate">Clockify</h3>
              <p className="text-[11px] text-fg-muted truncate">
                One-button time tracking on your stick
              </p>
            </div>
          </div>

          <span
            className={`inline-flex items-center gap-1 text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full border shrink-0 ${
              configured
                ? "bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                : "bg-amber-500/12 text-amber-700 dark:text-amber-300 border-amber-500/30"
            }`}
          >
            {configured && <CheckCircle2 className="w-3 h-3" />}
            {configured ? "Connected" : "Setup needed"}
          </span>
        </div>

        {configured ? (
          <div className="rounded-xl bg-surface-2/60 border border-border-subtle p-4 space-y-3">
            <div className="flex items-start gap-2.5 min-w-0">
              <FolderKanban className="w-4 h-4 text-sky-500 shrink-0 mt-0.5" />
              <div className="min-w-0">
                <div className="text-[10px] uppercase tracking-wider text-fg-muted">Active Project</div>
                <div className="text-sm font-bold text-fg truncate">
                  {cfg.clockify_project_name || "No Project"}
                </div>
                {cfg.clockify_description && (
                  <div className="text-xs text-fg-muted truncate mt-0.5">
                    “{cfg.clockify_description}”
                  </div>
                )}
              </div>
            </div>

            <div className="flex flex-wrap items-center gap-2 pt-1 text-[11px] font-mono text-fg-secondary">
              <span className="inline-flex items-center gap-1 px-2 py-1 rounded-lg bg-surface border border-border-subtle">
                <TimerReset className="w-3 h-3 text-sky-500" />
                {mergeMin > 0 ? `Merge ≤ ${mergeMin}m` : "No merge"}
              </span>
            </div>
          </div>
        ) : (
          <div className="rounded-xl bg-surface-2/55 border border-dashed border-border p-4 text-xs text-fg-muted leading-relaxed">
            Add your Clockify API key and choose a default project so you can start and pause timers directly from your M5StickS3.
          </div>
        )}
      </div>

      <div className="pt-3 border-t border-border-subtle flex items-center justify-end">
        <button
          type="button"
          onClick={onOpenSettings}
          className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-semibold bg-surface-2 hover:bg-surface-3 text-fg-secondary hover:text-fg border border-border-subtle transition-colors cursor-pointer"
        >
          <Settings2 className="w-3.5 h-3.5" />
          Clockify Settings
        </button>
      </div>
    </section>
  );
};
