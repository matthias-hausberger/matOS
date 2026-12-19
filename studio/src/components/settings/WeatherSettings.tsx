import React, { useState } from "react";
import { CloudSun, MapPin, Search } from "lucide-react";
import { DeviceConfigApi } from "./useDeviceConfig";
import { GeoResult } from "./types";
import { geocodeCity } from "../../companion/webApis";

export const WeatherSettings: React.FC<{ dc: DeviceConfigApi }> = ({ dc }) => {
  const cfg = dc.cfg!;
  const update = dc.update;
  const [geoQuery, setGeoQuery] = useState("");
  const [geoSearching, setGeoSearching] = useState(false);
  const [geoResults, setGeoResults] = useState<GeoResult[]>([]);

  const handleGeoSearch = async () => {
    const q = (geoQuery || cfg.weather_location || "").trim();
    if (!q) return;
    setGeoSearching(true);
    dc.setErrorMsg(null);
    try {
      const results = await geocodeCity(q);
      setGeoResults(results);
      if (!results.length) {
        dc.setErrorMsg(`No location found for "${q}".`);
      }
    } catch (e) {
      dc.setErrorMsg(e instanceof Error ? e.message : String(e));
    } finally {
      setGeoSearching(false);
    }
  };

  return (
    <div className="space-y-4">
      <div>
        <h4 className="text-xs font-bold uppercase tracking-wider text-fg-muted">
          Weather Location
        </h4>
        <p className="text-xs text-fg-muted mt-0.5">
          Search any city or enter exact coordinates for the Open-Meteo weather forecast on the stick.
        </p>
      </div>

      <div className="rounded-2xl bg-surface-2/55 border border-border-subtle p-4 space-y-3.5">
        <div className="flex flex-wrap items-center justify-between gap-2 pb-2.5 border-b border-border-subtle">
          <div className="flex items-center gap-2.5">
            <div className="w-8 h-8 rounded-xl bg-amber-500/15 border border-amber-500/30 flex items-center justify-center text-amber-600 dark:text-amber-400">
              <CloudSun className="w-4 h-4" />
            </div>
            <div>
              <div className="text-xs font-bold text-fg">{cfg.weather_location || "No city set"}</div>
              <div className="text-[11px] font-mono text-fg-muted flex items-center gap-1">
                <MapPin className="w-3 h-3 text-amber-500" />
                {cfg.weather_lat || "—"}, {cfg.weather_lon || "—"}
              </div>
            </div>
          </div>
        </div>

        <div className="flex gap-2">
          <input
            type="text"
            value={geoQuery}
            onChange={(e) => setGeoQuery(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === "Enter") handleGeoSearch();
            }}
            placeholder={cfg.weather_location || "Search city (e.g. Vienna, Munich)..."}
            className="flex-1 px-3 py-1.5 rounded-xl bg-input border border-border text-xs text-fg placeholder:text-fg-faint focus:border-amber-500 focus:outline-none"
          />
          <button
            type="button"
            disabled={geoSearching}
            onClick={handleGeoSearch}
            className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-semibold bg-amber-500/12 hover:bg-amber-500/20 text-amber-700 dark:text-amber-300 border border-amber-500/30 disabled:opacity-40 cursor-pointer shrink-0"
          >
            <Search className="w-3.5 h-3.5" />
            {geoSearching ? "Searching..." : "Search"}
          </button>
        </div>

        {geoResults.length > 0 && (
          <div className="rounded-xl bg-surface border border-border divide-y divide-border-subtle max-h-44 overflow-y-auto shadow-sm">
            {geoResults.map((g, idx) => (
              <button
                key={`${g.name}-${idx}`}
                type="button"
                onClick={() => {
                  update({
                    weather_location: g.name,
                    weather_lat: g.lat,
                    weather_lon: g.lon,
                  });
                  setGeoQuery(g.name);
                  setGeoResults([]);
                }}
                className="w-full text-left px-3 py-2 text-xs hover:bg-surface-2 flex items-center justify-between gap-2 cursor-pointer"
              >
                <span className="text-fg truncate">
                  {g.name}
                  {g.admin1 ? `, ${g.admin1}` : ""} ({g.country})
                </span>
                <span className="text-[10px] font-mono text-fg-muted shrink-0">
                  {g.lat}, {g.lon}
                </span>
              </button>
            ))}
          </div>
        )}

        <div className="grid grid-cols-1 sm:grid-cols-3 gap-2.5 pt-1">
          <div>
            <label className="block text-[11px] text-fg-muted mb-1">City Label</label>
            <input
              type="text"
              value={cfg.weather_location}
              onChange={(e) => update({ weather_location: e.target.value })}
              className="w-full px-2.5 py-1.5 rounded-xl bg-input border border-border text-xs text-fg focus:border-amber-500 focus:outline-none"
            />
          </div>
          <div>
            <label className="block text-[11px] text-fg-muted mb-1">Latitude</label>
            <input
              type="text"
              value={cfg.weather_lat}
              onChange={(e) => update({ weather_lat: e.target.value })}
              className="w-full px-2.5 py-1.5 rounded-xl bg-input border border-border text-xs font-mono text-fg focus:border-amber-500 focus:outline-none"
            />
          </div>
          <div>
            <label className="block text-[11px] text-fg-muted mb-1">Longitude</label>
            <input
              type="text"
              value={cfg.weather_lon}
              onChange={(e) => update({ weather_lon: e.target.value })}
              className="w-full px-2.5 py-1.5 rounded-xl bg-input border border-border text-xs font-mono text-fg focus:border-amber-500 focus:outline-none"
            />
          </div>
        </div>
      </div>
    </div>
  );
};
