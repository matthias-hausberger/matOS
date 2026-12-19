import React, { useCallback, useEffect, useState } from "react";
import {
  Cloud,
  CloudLightning,
  CloudRain,
  CloudSnow,
  CloudSun,
  Droplets,
  MapPin,
  RefreshCw,
  Settings2,
  Sun,
  Wind,
} from "lucide-react";
import { currentWeather } from "../companion/webApis";

interface Props {
  location: string;
  lat: string;
  lon: string;
  onOpenSettings: () => void;
}

interface WeatherData {
  temp_c: number | null;
  feels_like_c: number | null;
  humidity_pct: number | null;
  wind_kmh: number | null;
  weather_code: number;
  is_day: boolean;
  temp_max_c: number | null;
  temp_min_c: number | null;
  rain_prob_pct: number | null;
}

function describeWmo(code: number): { label: string; kind: "sun" | "partly" | "cloud" | "rain" | "snow" | "storm" } {
  if (code === 0) return { label: "Clear sky", kind: "sun" };
  if (code <= 2) return { label: "Partly cloudy", kind: "partly" };
  if (code === 3 || code === 45 || code === 48) return { label: "Cloudy", kind: "cloud" };
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return { label: "Rain", kind: "rain" };
  if ((code >= 71 && code <= 77) || code === 85 || code === 86) return { label: "Snow", kind: "snow" };
  if (code >= 95) return { label: "Thunderstorm", kind: "storm" };
  return { label: "Fair", kind: "partly" };
}

export const WeatherCard: React.FC<Props> = ({ location, lat, lon, onOpenSettings }) => {
  const [data, setData] = useState<WeatherData | null>(null);
  const [loading, setLoading] = useState(false);
  const [err, setErr] = useState<string | null>(null);

  const load = useCallback(async () => {
    if (!lat || !lon) return;
    setLoading(true);
    setErr(null);
    try {
      setData(await currentWeather(lat, lon));
    } catch {
      setErr("Could not fetch live weather");
    } finally {
      setLoading(false);
    }
  }, [lat, lon]);

  useEffect(() => {
    load();
  }, [load]);

  const info = describeWmo(data?.weather_code ?? 1);
  const WeatherIcon =
    info.kind === "sun"
      ? Sun
      : info.kind === "rain"
      ? CloudRain
      : info.kind === "snow"
      ? CloudSnow
      : info.kind === "storm"
      ? CloudLightning
      : info.kind === "cloud"
      ? Cloud
      : CloudSun;

  return (
    <section className="rounded-2xl border border-border-subtle bg-surface shadow-card p-5 flex flex-col justify-between gap-4">
      <div className="space-y-4">
        <div className="flex items-center justify-between gap-2">
          <div className="flex items-center gap-2.5 min-w-0">
            <div className="w-9 h-9 rounded-xl bg-amber-500/12 border border-amber-500/25 flex items-center justify-center text-amber-500 shrink-0">
              <WeatherIcon className="w-4.5 h-4.5" />
            </div>
            <div className="min-w-0">
              <h3 className="text-sm font-bold text-fg truncate">Weather</h3>
              <div className="text-[11px] text-fg-muted flex items-center gap-1 truncate">
                <MapPin className="w-3 h-3 shrink-0" />
                <span className="truncate">{location || "Not configured"}</span>
              </div>
            </div>
          </div>

          <button
            type="button"
            disabled={loading || !lat || !lon}
            onClick={load}
            title="Refresh weather"
            className="p-1.5 rounded-lg bg-surface-2 hover:bg-surface-3 text-fg-muted hover:text-fg border border-border-subtle disabled:opacity-40 cursor-pointer shrink-0"
          >
            <RefreshCw className={`w-3.5 h-3.5 ${loading ? "animate-spin" : ""}`} />
          </button>
        </div>

        {!lat || !lon ? (
          <div className="rounded-xl bg-surface-2/55 border border-dashed border-border p-4 text-xs text-fg-muted">
            Set a city in Weather settings to preview live weather here and on your stick.
          </div>
        ) : err ? (
          <div className="rounded-xl bg-surface-2/55 border border-border-subtle p-4 text-xs text-fg-muted">
            {err}
          </div>
        ) : (
          <div className="rounded-xl bg-surface-2/60 border border-border-subtle p-4 space-y-3">
            <div className="flex items-center gap-3.5">
              <div className="text-3xl font-bold tracking-tight font-mono text-fg">
                {data?.temp_c !== null && data?.temp_c !== undefined ? `${Math.round(data.temp_c)}°C` : "—"}
              </div>
              <div>
                <div className="text-xs font-semibold text-fg">{info.label}</div>
                <div className="text-[11px] font-mono text-fg-muted">
                  {data?.temp_min_c !== null && data?.temp_min_c !== undefined && data?.temp_max_c !== null && data?.temp_max_c !== undefined
                    ? `H ${Math.round(data.temp_max_c)}° · L ${Math.round(data.temp_min_c)}°`
                    : "Loading…"}
                  {data?.feels_like_c !== null && data?.feels_like_c !== undefined
                    ? ` · Feels ${Math.round(data.feels_like_c)}°`
                    : ""}
                </div>
              </div>
            </div>

            <div className="flex flex-wrap items-center gap-2 text-[11px] font-mono text-fg-secondary">
              <span className="inline-flex items-center gap-1 px-2 py-1 rounded-lg bg-surface border border-border-subtle">
                <Droplets className="w-3 h-3 text-sky-500" />
                {data?.rain_prob_pct ?? 0}% rain
              </span>
              <span className="inline-flex items-center gap-1 px-2 py-1 rounded-lg bg-surface border border-border-subtle">
                <Wind className="w-3 h-3 text-emerald-500" />
                {data?.wind_kmh !== null && data?.wind_kmh !== undefined ? `${Math.round(data.wind_kmh)} km/h` : "—"}
              </span>
            </div>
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
          Weather Settings
        </button>
      </div>
    </section>
  );
};
