import React, { useEffect, useRef, useState } from "react";
import { Send, Terminal, Trash2 } from "lucide-react";
import { SerialEntry } from "../types";

interface Props {
  logs: SerialEntry[];
  running: boolean;
  onClear: () => void;
  onSend: (text: string) => void;
}

function formatTimestamp(ts: number): string {
  if (!ts) return "--:--:--.---";
  const d = new Date(ts * 1000);
  const hh = String(d.getHours()).padStart(2, "0");
  const mm = String(d.getMinutes()).padStart(2, "0");
  const ss = String(d.getSeconds()).padStart(2, "0");
  const ms = String(d.getMilliseconds()).padStart(3, "0");
  return `${hh}:${mm}:${ss}.${ms}`;
}

export const SerialMonitor: React.FC<Props> = ({ logs, running, onClear, onSend }) => {
  const [input, setInput] = useState("");
  const endRef = useRef<HTMLDivElement>(null);

  useEffect(() => {
    endRef.current?.scrollIntoView({ behavior: "auto" });
  }, [logs.length]);

  const handleSubmit = (e: React.FormEvent) => {
    e.preventDefault();
    if (!input.trim()) return;
    onSend(input);
    setInput("");
  };

  return (
    <div className="h-52 shrink-0 border-t border-border-subtle bg-terminal flex flex-col">
      <div className="px-3.5 py-1.5 border-b border-border-subtle flex items-center justify-between bg-surface">
        <div className="flex items-center gap-2 text-xs font-semibold text-fg-secondary">
          <Terminal className="w-3.5 h-3.5 text-orange-500" />
          Serial Monitor (UART0 / USB-JTAG)
          <span className="text-[10px] font-mono text-fg-muted">
            {logs.length} lines
          </span>
        </div>
        <button
          type="button"
          onClick={onClear}
          className="inline-flex items-center gap-1 px-2 py-0.5 rounded-md text-[11px] text-fg-muted hover:text-fg hover:bg-surface-2 transition-colors cursor-pointer"
        >
          <Trash2 className="w-3 h-3" />
          Clear
        </button>
      </div>

      <div className="flex-1 overflow-y-auto px-3.5 py-2 font-mono text-[11px] leading-relaxed space-y-0.5 select-text">
        {logs.length === 0 ? (
          <div className="text-fg-faint italic">
            Waiting for output — start a firmware to see live timestamped UART logs.
          </div>
        ) : (
          logs.map((entry, idx) => (
            <div key={idx} className="whitespace-pre-wrap break-all flex items-baseline gap-2">
              <span className="text-[10px] text-fg-faint shrink-0 select-none">
                {formatTimestamp(entry.ts)}
              </span>
              <span
                className={
                  entry.stream === "system"
                    ? "text-orange-600 dark:text-orange-400/90"
                    : entry.stream === "tx"
                    ? "text-sky-600 dark:text-sky-400"
                    : entry.line.includes("[WARN") || entry.line.startsWith("W (")
                    ? "text-amber-600 dark:text-amber-300"
                    : entry.line.includes("[ERROR") || entry.line.startsWith("E (")
                    ? "text-rose-600 dark:text-rose-400"
                    : "text-fg-secondary"
                }
              >
                {entry.stream === "tx" ? `> ${entry.line}` : entry.line}
              </span>
            </div>
          ))
        )}
        <div ref={endRef} />
      </div>

      <form
        onSubmit={handleSubmit}
        className="px-3 py-1.5 border-t border-border-subtle flex items-center gap-2 bg-surface"
      >
        <input
          type="text"
          value={input}
          disabled={!running}
          onChange={(e) => setInput(e.target.value)}
          placeholder={running ? "Send UART input..." : "Emulator stopped"}
          className="flex-1 bg-transparent text-xs font-mono text-fg placeholder:text-fg-faint focus:outline-none disabled:opacity-40"
        />
        <button
          type="submit"
          disabled={!running || !input.trim()}
          className="inline-flex items-center gap-1 px-2.5 py-1 rounded-lg text-[11px] font-medium bg-surface-2 hover:bg-surface-3 text-fg border border-border-subtle disabled:opacity-40 cursor-pointer"
        >
          <Send className="w-3 h-3" />
          Send
        </button>
      </form>
    </div>
  );
};
