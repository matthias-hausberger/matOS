import React, { useState } from "react";
import { SlidersHorizontal } from "lucide-react";
import { formatDuration } from "./types";

interface ToggleSwitchProps {
  checked: boolean;
  onChange: (checked: boolean) => void;
  disabled?: boolean;
  accent?: "sky" | "emerald" | "amber" | "violet";
  label?: string;
}

const ACCENT_TRACK: Record<NonNullable<ToggleSwitchProps["accent"]>, string> = {
  sky: "bg-sky-500 border-sky-500/70",
  emerald: "bg-emerald-500 border-emerald-500/70",
  amber: "bg-amber-500 border-amber-500/70",
  violet: "bg-violet-500 border-violet-500/70",
};

export const ToggleSwitch: React.FC<ToggleSwitchProps> = ({
  checked,
  onChange,
  disabled = false,
  accent = "sky",
  label,
}) => (
  <button
    type="button"
    role="switch"
    aria-checked={checked}
    aria-label={label}
    disabled={disabled}
    onClick={() => onChange(!checked)}
    className={`relative inline-flex h-5 w-9 shrink-0 items-center rounded-full border transition-colors cursor-pointer disabled:opacity-40 disabled:cursor-not-allowed ${
      checked ? ACCENT_TRACK[accent] : "bg-surface-3 border-border"
    }`}
  >
    <span
      className={`inline-block h-3.5 w-3.5 rounded-full bg-white shadow-sm transition-transform ${
        checked ? "translate-x-[18px]" : "translate-x-[2px]"
      }`}
    />
  </button>
);

interface ToggleRowProps {
  title: string;
  description?: string;
  checked: boolean;
  onChange: (checked: boolean) => void;
  disabled?: boolean;
  accent?: "sky" | "emerald" | "amber" | "violet";
  badge?: React.ReactNode;
}

export const ToggleRow: React.FC<ToggleRowProps> = ({
  title,
  description,
  checked,
  onChange,
  disabled = false,
  accent = "sky",
  badge,
}) => (
  <div
    className={`flex items-center justify-between gap-3 rounded-xl px-3.5 py-2.5 border transition-colors ${
      disabled
        ? "bg-surface-2/40 border-border-subtle opacity-55"
        : "bg-surface border-border-subtle hover:border-border-strong"
    }`}
  >
    <div className="min-w-0 space-y-0.5">
      <div className="flex items-center gap-2 flex-wrap">
        <span className="text-xs font-semibold text-fg">{title}</span>
        {badge}
      </div>
      {description && <p className="text-[11px] text-fg-muted leading-snug">{description}</p>}
    </div>
    <ToggleSwitch checked={checked} onChange={onChange} disabled={disabled} accent={accent} label={title} />
  </div>
);

export interface DurationPreset {
  label: string;
  seconds: number;
}

interface DurationPickerProps {
  label: string;
  hint?: string;
  value: number;
  presets: DurationPreset[];
  accent?: "emerald" | "amber" | "sky" | "rose";
  onChange: (seconds: number) => void;
}

const ACCENT_PILL: Record<NonNullable<DurationPickerProps["accent"]>, string> = {
  emerald: "bg-emerald-500 text-white border-emerald-500 shadow-sm",
  amber: "bg-amber-500 text-white border-amber-500 shadow-sm",
  sky: "bg-sky-500 text-white border-sky-500 shadow-sm",
  rose: "bg-rose-500 text-white border-rose-500 shadow-sm",
};

export const DurationPicker: React.FC<DurationPickerProps> = ({
  label,
  hint,
  value,
  presets,
  accent = "sky",
  onChange,
}) => {
  const isPreset = presets.some((p) => p.seconds === value);
  const [customOpen, setCustomOpen] = useState(false);
  const showCustom = customOpen || !isPreset;

  const initialUnit: "s" | "m" = value > 0 && value % 60 !== 0 ? "s" : "m";
  const [unit, setUnit] = useState<"s" | "m">(initialUnit);

  const displayNum = unit === "m" ? Math.round(value / 60) : value;

  const handleCustomNumChange = (raw: string) => {
    const parsed = Math.max(0, Math.round(Number(raw) || 0));
    const sec = unit === "m" ? Math.min(14400, parsed * 60) : Math.min(14400, parsed);
    onChange(sec);
  };

  return (
    <div className="space-y-2">
      <div className="flex items-baseline justify-between gap-2">
        <div>
          <div className="text-xs font-semibold text-fg">{label}</div>
          {hint && <div className="text-[10px] text-fg-muted">{hint}</div>}
        </div>
        <span className="text-[11px] font-mono font-semibold text-fg-secondary shrink-0">
          {formatDuration(value)}
        </span>
      </div>

      <div className="flex flex-wrap gap-1.5">
        {presets.map((p) => {
          const active = value === p.seconds && !customOpen;
          return (
            <button
              key={p.seconds}
              type="button"
              onClick={() => {
                setCustomOpen(false);
                onChange(p.seconds);
              }}
              className={`px-2.5 py-1 rounded-lg text-[11px] font-mono font-semibold border transition-all cursor-pointer ${
                active
                  ? ACCENT_PILL[accent]
                  : "bg-surface text-fg-secondary border-border-subtle hover:border-border-strong hover:text-fg"
              }`}
            >
              {p.label}
            </button>
          );
        })}
        <button
          type="button"
          onClick={() => setCustomOpen((o) => !o)}
          title="Set custom duration"
          className={`inline-flex items-center gap-1 px-2 py-1 rounded-lg text-[11px] font-mono font-semibold border transition-all cursor-pointer ${
            showCustom
              ? "bg-surface-3 text-fg border-border-strong"
              : "bg-surface/70 text-fg-muted border-border-subtle hover:border-border-strong hover:text-fg"
          }`}
        >
          <SlidersHorizontal className="w-3 h-3" />
          {!isPreset ? formatDuration(value) : "Custom"}
        </button>
      </div>

      {showCustom && (
        <div className="flex items-center gap-2 pt-0.5">
          <input
            type="number"
            min={0}
            max={unit === "m" ? 240 : 14400}
            value={displayNum}
            onChange={(e) => handleCustomNumChange(e.target.value)}
            className="w-24 px-2.5 py-1 rounded-lg bg-input border border-border text-xs font-mono text-fg focus:border-sky-500 focus:outline-none"
          />
          <div className="inline-flex rounded-lg bg-surface-2 border border-border-subtle p-0.5">
            <button
              type="button"
              onClick={() => setUnit("s")}
              className={`px-2 py-0.5 rounded-md text-[10px] font-mono font-semibold cursor-pointer ${
                unit === "s" ? "bg-surface text-fg shadow-xs" : "text-fg-muted hover:text-fg"
              }`}
            >
              sec
            </button>
            <button
              type="button"
              onClick={() => setUnit("m")}
              className={`px-2 py-0.5 rounded-md text-[10px] font-mono font-semibold cursor-pointer ${
                unit === "m" ? "bg-surface text-fg shadow-xs" : "text-fg-muted hover:text-fg"
              }`}
            >
              min
            </button>
          </div>
          <span className="text-[10px] text-fg-muted">0 = Never (max 4h)</span>
        </div>
      )}
    </div>
  );
};
