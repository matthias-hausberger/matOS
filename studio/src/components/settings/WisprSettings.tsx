import React from "react";
import { Keyboard } from "lucide-react";
import { IS_WEB, LOCAL_ONLY_HINT } from "../../companion/env";
import { DeviceConfigApi } from "./useDeviceConfig";
import { ToggleRow } from "./controls";

const HOTKEYS: { id: "fn" | "right_option" | "right_command"; keycap: string; label: string; sub: string }[] = [
  { id: "fn", keycap: "fn", label: "Globe / fn", sub: "Default Wispr hotkey" },
  { id: "right_option", keycap: "⌥", label: "Right Option", sub: "Right Alt key" },
  { id: "right_command", keycap: "⌘", label: "Right Command", sub: "Right Cmd key" },
];

export const WisprSettings: React.FC<{ dc: DeviceConfigApi }> = ({ dc }) => {
  const cfg = dc.cfg!;
  const update = dc.update;
  const enabled = cfg.wispr_enabled ?? false;
  const hotkey = cfg.wispr_hotkey ?? "fn";

  return (
    <div className="space-y-4">
      <div>
        <h4 className="text-xs font-bold uppercase tracking-wider text-fg-muted">
          Voice &amp; Wispr Flow Trigger
        </h4>
        <p className="text-xs text-fg-muted mt-0.5">
          Hold a macOS dictation hotkey automatically whenever you hold the M5 Push-to-Talk button on the stick.
        </p>
      </div>

      {IS_WEB && (
        <div className="rounded-xl px-3.5 py-2 text-xs bg-surface-2 text-fg-muted border border-border-subtle">
          {LOCAL_ONLY_HINT}: a website cannot press keys on your computer. Run the Companion locally (pnpm dev) to use
          this.
        </div>
      )}

      <div
        className={`rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-4 ${
          IS_WEB ? "opacity-50 pointer-events-none" : ""
        }`}
        aria-disabled={IS_WEB}
      >
        <ToggleRow
          title="Enable Wispr Flow Trigger"
          description="Holds the chosen macOS modifier key while M5 PTT is active (works over Wi-Fi and Bluetooth; needs the Accessibility permission)."
          checked={enabled}
          onChange={(checked) => update({ wispr_enabled: checked })}
          accent="violet"
        />

        <div className="space-y-2">
          <div className="flex items-center gap-1.5 text-xs font-semibold text-fg">
            <Keyboard className="w-3.5 h-3.5 text-violet-500" />
            macOS Hotkey to Hold
          </div>
          <div className="grid grid-cols-1 sm:grid-cols-3 gap-2">
            {HOTKEYS.map((hk) => {
              const active = hotkey === hk.id;
              return (
                <button
                  key={hk.id}
                  type="button"
                  onClick={() => update({ wispr_hotkey: hk.id })}
                  className={`rounded-xl p-3 text-left border transition-all cursor-pointer ${
                    active
                      ? "bg-violet-500/12 border-violet-500/55 shadow-xs"
                      : "bg-surface border-border-subtle hover:border-border-strong"
                  }`}
                >
                  <div className="flex items-center justify-between gap-2">
                    <span
                      className={`inline-flex items-center justify-center min-w-[28px] h-7 px-2 rounded-lg font-mono text-xs font-bold border ${
                        active
                          ? "bg-violet-500/20 border-violet-500/45 text-violet-700 dark:text-violet-200"
                          : "bg-surface-2 border-border text-fg-secondary"
                      }`}
                    >
                      {hk.keycap}
                    </span>
                    {active && (
                      <span className="text-[9px] font-mono font-bold text-violet-600 dark:text-violet-300 uppercase">
                        Selected
                      </span>
                    )}
                  </div>
                  <div className="text-xs font-semibold text-fg mt-2">{hk.label}</div>
                  <div className="text-[10px] text-fg-muted">{hk.sub}</div>
                </button>
              );
            })}
          </div>
        </div>

        <p className="text-[11px] font-mono text-fg-faint">
          Stored on the stick — travels with your device to any Mac running the local Companion.
        </p>
      </div>
    </div>
  );
};
