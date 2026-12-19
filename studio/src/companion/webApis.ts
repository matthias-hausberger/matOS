import type { ClockifyWorkspace, GeoResult } from "../components/settings/types";

// Open-Meteo and Clockify both allow requests straight from the browser, so no server is involved.

export async function geocodeCity(q: string): Promise<GeoResult[]> {
  const url = new URL("https://geocoding-api.open-meteo.com/v1/search");
  url.search = new URLSearchParams({ name: q.trim(), count: "5", language: "en", format: "json" }).toString();
  const r = await fetch(url);
  if (!r.ok) throw new Error(`Location search failed (HTTP ${r.status}).`);
  const data = (await r.json()) as {
    results?: { name?: string; admin1?: string; country_code?: string; latitude?: number; longitude?: number }[];
  };
  return (data.results || []).map((item) => ({
    name: item.name || "",
    admin1: item.admin1 || "",
    country: item.country_code || "",
    lat: Number(item.latitude || 0).toFixed(4),
    lon: Number(item.longitude || 0).toFixed(4),
  }));
}

export interface CurrentWeather {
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

export async function currentWeather(lat: string, lon: string): Promise<CurrentWeather> {
  const url = new URL("https://api.open-meteo.com/v1/forecast");
  url.search = new URLSearchParams({
    latitude: lat.trim(),
    longitude: lon.trim(),
    current: "temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,wind_speed_10m,is_day",
    daily: "temperature_2m_max,temperature_2m_min,precipitation_probability_max",
    timezone: "auto",
    forecast_days: "1",
  }).toString();
  const r = await fetch(url);
  if (!r.ok) throw new Error(`Weather unavailable (HTTP ${r.status}).`);
  const data = await r.json();
  const cur = data.current || {};
  const daily = data.daily || {};
  return {
    temp_c: cur.temperature_2m ?? null,
    feels_like_c: cur.apparent_temperature ?? null,
    humidity_pct: cur.relative_humidity_2m ?? null,
    wind_kmh: cur.wind_speed_10m ?? null,
    weather_code: cur.weather_code ?? 0,
    is_day: Boolean(cur.is_day ?? 1),
    temp_max_c: daily.temperature_2m_max?.[0] ?? null,
    temp_min_c: daily.temperature_2m_min?.[0] ?? null,
    rain_prob_pct: daily.precipitation_probability_max?.[0] ?? null,
  };
}

const CLOCKIFY = "https://api.clockify.me/api/v1";

export async function discoverClockify(apiKey: string): Promise<{
  user_id: string;
  user_name: string;
  active_workspace: string;
  workspaces: ClockifyWorkspace[];
}> {
  const headers = { "X-Api-Key": apiKey.trim(), Accept: "application/json" };
  const rUser = await fetch(`${CLOCKIFY}/user`, { headers });
  if (!rUser.ok) throw new Error(`Clockify API error (HTTP ${rUser.status}): check your API key.`);
  const user = await rUser.json();
  const rWs = await fetch(`${CLOCKIFY}/workspaces`, { headers });
  if (!rWs.ok) throw new Error(`Clockify API error (HTTP ${rWs.status}).`);
  const wsRaw = (await rWs.json()) as { id: string; name?: string }[];
  const workspaces = await Promise.all(
    wsRaw.map(async (ws) => {
      const r = await fetch(`${CLOCKIFY}/workspaces/${ws.id}/projects?archived=false&page-size=100`, { headers });
      const projects = r.ok
        ? ((await r.json()) as { id: string; name: string; color?: string }[]).map((p) => ({
            id: p.id,
            name: p.name,
            color: p.color || "#38bdf8",
          }))
        : [];
      return { id: ws.id, name: ws.name || ws.id, projects };
    })
  );
  return {
    user_id: user.id || "",
    user_name: user.name || "",
    active_workspace: user.activeWorkspace || user.defaultWorkspace || "",
    workspaces,
  };
}
