import React from "react";
import { FlaskConical, Sparkles } from "lucide-react";
import { DeviceConfigApi } from "./useDeviceConfig";
import { DeviceConfig } from "./types";

type MattyKey = "matty_sound" | "matty_hat" | "matty_color" | "matty_item" | "matty_time" | "matty_weather" | "matty_events";

interface MattyOption {
  key: MattyKey;
  title: string;
  hint: string;
  fallback: number;
  values: string[];
}

export const MATTY_OPTIONS: MattyOption[] = [
  { key: "matty_sound", title: "Sound", hint: "Volume of Matty's beeps and voice. Keep it low on battery.", fallback: 1, values: ["Off", "Low", "Medium", "High"] },
  { key: "matty_hat", title: "Hat", hint: "Auto: Santa in December, a party hat on his birthday.", fallback: 0, values: ["Auto", "None", "Party", "Crown", "Santa", "Sprout", "Shades"] },
  { key: "matty_color", title: "Color", hint: "Auto changes his fur color every day.", fallback: 0, values: ["Auto", "Peach", "Lavender", "Sky", "Butter", "Pink", "Coral"] },
  { key: "matty_item", title: "Treat", hint: "What the M5 button tosses into his world.", fallback: 0, values: ["Random", "Cookie", "Ball", "Star", "Shroom"] },
  { key: "matty_time", title: "Time of day", hint: "System follows the clock at the Weather location. Night sends him to sleep. Sunrise and Sunset freeze the twilight light.", fallback: 0, values: ["System", "Day", "Night", "Sunrise", "Sunset"] },
  { key: "matty_weather", title: "Weather", hint: "System follows the Weather tool. Without a connection a random sky is picked once per boot (fair weather is more likely).", fallback: 0, values: ["System", "Sunny", "Cloudy", "Rain", "Downpour", "Storm", "Snow"] },
  { key: "matty_events", title: "Surprise events", hint: "How often something happens with a loud announcement: all the time (about every 5 min), sometimes (about every 15 min) or rarely (about every 60 min). Intervals are approximate.", fallback: 1, values: ["All the time", "Sometimes", "Rarely"] },
];

const TEST_GROUPS: { title: string; items: [string, number][] }[] = [
  { title: "Random events (watch)", items: [["Random event", 30], ["UFO", 1], ["Meteor shower", 2], ["Ghost", 3], ["Sky whale", 4], ["Glitch", 5], ["Pizza drone", 6]] },
  { title: "Mini games (press buttons)", items: [["Heavy rock", 7], ["Rocket", 8], ["Showdown", 9], ["Shhh!", 10], ["Alien code", 11], ["Robot fight", 12], ["Space", 13]] },
  { title: "Dive", items: [["Go diving", 20]] },
  { title: "House", items: [["Build house & trees (fast)", 21], ["Go into the house", 22], ["Come out", 23]] },
];

export function mattySummary(cfg: DeviceConfig): string {
  const pick = (k: MattyKey) => {
    const o = MATTY_OPTIONS.find((m) => m.key === k)!;
    return o.values[cfg[k] ?? o.fallback] ?? o.values[o.fallback];
  };
  return `Sound ${pick("matty_sound")} · ${pick("matty_time")} · ${pick("matty_weather")}`;
}

export const MattySettings: React.FC<{ dc: DeviceConfigApi }> = ({ dc }) => {
  const cfg = dc.cfg!;
  const update = dc.update;

  return (
    <div className="space-y-4">
      <div>
        <h4 className="text-lg font-bold text-fg">Matty on a Stick</h4>
        <p className="text-xs text-fg-muted mt-0.5">
          Look, sound and world of your pet. The same options are on the stick (Matty → B short press). Changes apply within a couple of seconds, even while Matty is open.
        </p>
      </div>

      <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-4">
        <div className="flex items-center gap-2.5 pb-2.5 border-b border-border-subtle">
          <div className="w-8 h-8 rounded-xl bg-orange-500/15 border border-orange-500/30 flex items-center justify-center text-orange-600 dark:text-orange-400">
            <Sparkles className="w-4 h-4" />
          </div>
          <div className="text-xs font-bold text-fg">Appearance &amp; world</div>
        </div>

        {MATTY_OPTIONS.map((opt) => {
          const current = cfg[opt.key] ?? opt.fallback;
          return (
            <div key={opt.key} className="space-y-1.5">
              <div>
                <div className="text-xs font-semibold text-fg">{opt.title}</div>
                <p className="text-[11px] text-fg-muted leading-snug">{opt.hint}</p>
              </div>
              <div className="flex flex-wrap gap-1.5">
                {opt.values.map((label, idx) => {
                  const active = current === idx;
                  return (
                    <button
                      key={label}
                      type="button"
                      onClick={() => update({ [opt.key]: idx })}
                      className={`px-3 py-1.5 rounded-xl text-xs font-semibold border transition-all cursor-pointer ${
                        active
                          ? "bg-orange-500/12 border-orange-500/55 text-orange-700 dark:text-orange-300 shadow-xs"
                          : "bg-surface border-border-subtle text-fg-secondary hover:border-border-strong hover:text-fg"
                      }`}
                    >
                      {label}
                    </button>
                  );
                })}
              </div>
            </div>
          );
        })}
      </div>

      <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3">
        <div className="flex items-center gap-2.5 pb-2.5 border-b border-border-subtle">
          <div className="w-8 h-8 rounded-xl bg-violet-500/15 border border-violet-500/30 flex items-center justify-center text-violet-600 dark:text-violet-400">
            <FlaskConical className="w-4 h-4" />
          </div>
          <div>
            <div className="text-xs font-bold text-fg">Test on the stick</div>
            <p className="text-[11px] text-fg-muted leading-snug">Starts the state right away. Matty has to be open on the stick. Nothing is saved.</p>
          </div>
        </div>
        {TEST_GROUPS.map((g) => (
          <div key={g.title} className="space-y-1.5">
            <div className="text-xs font-semibold text-fg">{g.title}</div>
            <div className="flex flex-wrap gap-1.5">
              {g.items.map(([label, cmd]) => (
                <button
                  key={label}
                  type="button"
                  onClick={() => dc.sendMattyTest(cmd)}
                  className="px-3 py-1.5 rounded-xl text-xs font-semibold border transition-all cursor-pointer bg-surface border-border-subtle text-fg-secondary hover:border-border-strong hover:text-fg"
                >
                  {label}
                </button>
              ))}
            </div>
          </div>
        ))}
      </div>
    </div>
  );
};
