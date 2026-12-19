import { AlertTriangle, ExternalLink } from "lucide-react";
import { bluetoothSupported, COMPANION_VERSION, serialSupported } from "./companion/env";
import { useCompanion } from "./companion/useCompanion";
import { CompanionView } from "./components/CompanionView";
import { ThemeToggle } from "./theme";

/** The hosted web Companion: everything runs in this tab (Web Bluetooth + Web Serial), no server. */
export default function CompanionApp() {
  const c = useCompanion(null);
  const hasBle = bluetoothSupported();
  const hasSerial = serialSupported();

  return (
    <div className="h-screen w-screen overflow-hidden flex flex-col bg-canvas text-fg">
      <header className="relative z-40 px-4 py-2.5 border-b border-border-subtle bg-chrome backdrop-blur-md flex items-center justify-between gap-3 shrink-0">
        <div className="min-w-0 flex items-center gap-2">
          <span
            className={`w-2 h-2 rounded-full shrink-0 ${
              c.bleState.status === "connected" || c.serialState.status !== "idle"
                ? "bg-emerald-500 shadow-[0_0_8px_#10b981]"
                : "bg-fg-faint"
            }`}
          />
          <span className="text-sm font-bold text-fg truncate">MatOS Companion</span>
          <span className="text-[11px] font-mono px-2 py-0.5 rounded-lg bg-surface text-fg-secondary border border-border-subtle">
            v{COMPANION_VERSION}
          </span>
          {c.ptt.ptt_active && (
            <span className="text-[10px] font-mono font-bold px-2 py-0.5 rounded-full bg-rose-500/15 text-rose-600 dark:text-rose-300 border border-rose-500/35 animate-pulse">
              ● MIC LIVE
            </span>
          )}
        </div>
        <div className="flex items-center gap-2 shrink-0">
          <a
            href="https://github.com/matthias-hausberger/matOS"
            target="_blank"
            rel="noreferrer"
            title="Source code and releases"
            className="inline-flex items-center gap-1 px-2 py-1 rounded-lg text-[11px] font-semibold text-fg-muted hover:text-fg hover:bg-surface-2"
          >
            GitHub
            <ExternalLink className="w-3 h-3" />
          </a>
          <ThemeToggle />
        </div>
      </header>

      {(!hasBle || !hasSerial) && (
        <div
          className={`px-5 py-2.5 text-xs flex items-start gap-2 border-b ${
            !hasBle && !hasSerial
              ? "bg-rose-500/12 text-rose-700 dark:text-rose-300 border-rose-500/30"
              : "bg-amber-500/12 text-amber-800 dark:text-amber-200 border-amber-500/30"
          }`}
        >
          <AlertTriangle className="w-4 h-4 shrink-0 mt-px" />
          <span>
            {!hasBle && !hasSerial
              ? "This browser cannot talk to the stick: it supports neither Web Bluetooth nor Web Serial. Open the Companion in Chrome or Edge on a desktop computer."
              : !hasBle
              ? "This browser has no Web Bluetooth, so only USB-C works. Use Chrome or Edge for Bluetooth."
              : "This browser has no Web Serial, so USB-C installs are not available. Use Chrome or Edge on a desktop computer."}
          </span>
        </div>
      )}

      <CompanionView c={c} />
    </div>
  );
}
