export interface ClockifyProject {
  id: string;
  name: string;
  color: string;
}

export interface ClockifyWorkspace {
  id: string;
  name: string;
  projects: ClockifyProject[];
}

export type StickAppId = "matty" | "clockify" | "weather" | "mic_ptt" | "imu" | "walkie" | "games" | "pomodoro";

export const ALL_STICK_APPS: StickAppId[] = ["matty", "clockify", "weather", "mic_ptt", "imu", "walkie", "games", "pomodoro"];

export interface WifiEntry {
  ssid: string;
  password: string;
}

export interface DeviceConfig {
  wifi_ssid: string;
  wifi_password: string;
  wifi_networks?: WifiEntry[];
  ota_url: string;
  clockify_api_key: string;
  clockify_workspace_id: string;
  clockify_user_id: string;
  clockify_project_id: string;
  clockify_project_name: string;
  clockify_description: string;
  weather_location: string;
  weather_lat: string;
  weather_lon: string;
  device_ip: string;
  display_shake_wake?: boolean;
  clockify_keep_awake?: boolean;
  clockify_merge_min?: number;
  display_off_bat_s?: number;
  auto_off_bat_s?: number;
  display_off_usb_s?: number;
  auto_off_usb_s?: number;
  charge_limit_pct?: number;
  display_brightness_pct?: number;
  radio_wifi?: boolean;
  radio_ble?: boolean;
  wispr_enabled?: boolean;
  wispr_hotkey?: string;
  enabled_apps?: StickAppId[];
  matty_hat?: number;
  matty_color?: number;
  matty_item?: number;
  matty_sound?: number;
  matty_time?: number;
  matty_weather?: number;
  matty_events?: number;
  update_channel?: "stable" | "beta" | "alpha";
}

export function getEnabledApps(cfg: DeviceConfig | null | undefined): StickAppId[] {
  if (!cfg || !Array.isArray(cfg.enabled_apps)) return [...ALL_STICK_APPS];
  return cfg.enabled_apps.filter((a): a is StickAppId => (ALL_STICK_APPS as string[]).includes(a));
}

export interface GeoResult {
  name: string;
  admin1: string;
  country: string;
  lat: string;
  lon: string;
}

export function getWifiList(cfg: DeviceConfig): WifiEntry[] {
  if (Array.isArray(cfg.wifi_networks)) return cfg.wifi_networks;
  return cfg.wifi_ssid ? [{ ssid: cfg.wifi_ssid, password: cfg.wifi_password || "" }] : [];
}

export function formatDuration(seconds: number | undefined): string {
  const s = Math.max(0, Math.round(seconds ?? 0));
  if (s === 0) return "Never";
  if (s < 60) return `${s}s`;
  if (s % 3600 === 0) {
    const h = s / 3600;
    return `${h}h`;
  }
  if (s % 60 === 0) {
    const m = s / 60;
    return `${m} min`;
  }
  const m = Math.floor(s / 60);
  const rem = s % 60;
  return `${m}m ${rem}s`;
}

export function formatDurationCompact(seconds: number | undefined): string {
  const s = Math.max(0, Math.round(seconds ?? 0));
  if (s === 0) return "Never";
  if (s < 60) return `${s}s`;
  if (s % 3600 === 0) return `${s / 3600}h`;
  if (s % 60 === 0) return `${s / 60}m`;
  return `${Math.floor(s / 60)}m${s % 60}s`;
}

function clampSeconds(val: unknown, fallback: number): number {
  const n = Number(val);
  if (!Number.isFinite(n)) return fallback;
  return Math.max(0, Math.min(14400, Math.round(n)));
}

export function toRawJson(cfg: DeviceConfig): string {
  const structured = {
    power: {
      on_battery: {
        display_off_s: cfg.display_off_bat_s ?? 60,
        auto_off_s: cfg.auto_off_bat_s ?? 300,
      },
      plugged_in: {
        display_off_s: cfg.display_off_usb_s ?? 300,
        auto_off_s: cfg.auto_off_usb_s ?? 0,
      },
      charge_limit_pct: cfg.charge_limit_pct ?? 100,
    },
    display: {
      brightness_pct: cfg.display_brightness_pct ?? 80,
      shake_to_wake: cfg.display_shake_wake ?? false,
    },
    radios: {
      wifi: cfg.radio_wifi ?? true,
      ble: cfg.radio_ble ?? true,
    },
    wifi: getWifiList(cfg),
    weather: {
      location: cfg.weather_location || "",
      lat: cfg.weather_lat || "",
      lon: cfg.weather_lon || "",
    },
    clockify: {
      api_key: cfg.clockify_api_key || "",
      workspace_id: cfg.clockify_workspace_id || "",
      user_id: cfg.clockify_user_id || "",
      project_id: cfg.clockify_project_id || "",
      project_name: cfg.clockify_project_name || "",
      description: cfg.clockify_description || "",
      keep_display_on: cfg.clockify_keep_awake ?? false,
      merge_gap_min: cfg.clockify_merge_min ?? 5,
    },
    wispr: {
      enabled: cfg.wispr_enabled ?? false,
      hotkey: cfg.wispr_hotkey ?? "fn",
    },
    apps: getEnabledApps(cfg),
    matty: {
      sound: cfg.matty_sound ?? 1,
      hat: cfg.matty_hat ?? 0,
      color: cfg.matty_color ?? 0,
      treat: cfg.matty_item ?? 0,
      time: cfg.matty_time ?? 0,
      weather: cfg.matty_weather ?? 0,
      events: cfg.matty_events ?? 1,
    },
  };
  return JSON.stringify(structured, null, 2);
}

export function parseRawJson(rawText: string, base: DeviceConfig): DeviceConfig {
  const obj = JSON.parse(rawText);
  if (!obj || typeof obj !== "object" || Array.isArray(obj)) {
    throw new Error("Root JSON value must be an object.");
  }
  const next: DeviceConfig = { ...base };

  if (obj.power && typeof obj.power === "object") {
    const bat = obj.power.on_battery;
    if (bat && typeof bat === "object") {
      if (bat.display_off_s !== undefined) {
        next.display_off_bat_s = clampSeconds(bat.display_off_s, next.display_off_bat_s ?? 60);
      }
      if (bat.auto_off_s !== undefined) {
        next.auto_off_bat_s = clampSeconds(bat.auto_off_s, next.auto_off_bat_s ?? 300);
      }
    }
    const usb = obj.power.plugged_in;
    if (usb && typeof usb === "object") {
      if (usb.display_off_s !== undefined) {
        next.display_off_usb_s = clampSeconds(usb.display_off_s, next.display_off_usb_s ?? 300);
      }
      if (usb.auto_off_s !== undefined) {
        next.auto_off_usb_s = clampSeconds(usb.auto_off_s, next.auto_off_usb_s ?? 0);
      }
    }
    if (obj.power.charge_limit_pct !== undefined) {
      const cl = Number(obj.power.charge_limit_pct);
      if (Number.isFinite(cl)) next.charge_limit_pct = Math.max(50, Math.min(100, Math.round(cl)));
    }
  }

  if (obj.display && typeof obj.display === "object") {
    if (obj.display.brightness_pct !== undefined) {
      const b = Number(obj.display.brightness_pct);
      if (Number.isFinite(b)) next.display_brightness_pct = Math.max(10, Math.min(100, Math.round(b)));
    }
    if (obj.display.shake_to_wake !== undefined) next.display_shake_wake = Boolean(obj.display.shake_to_wake);
  }

  if (obj.radios && typeof obj.radios === "object") {
    if (obj.radios.wifi !== undefined) next.radio_wifi = Boolean(obj.radios.wifi);
    if (obj.radios.ble !== undefined) next.radio_ble = Boolean(obj.radios.ble);
  }

  if ("wifi" in obj) {
    if (!Array.isArray(obj.wifi)) {
      throw new Error("'wifi' must be an array of { ssid, password } objects.");
    }
    const nets: WifiEntry[] = obj.wifi
      .filter((w: unknown) => w && typeof w === "object")
      .map((w: Record<string, unknown>) => ({
        ssid: String(w.ssid ?? ""),
        password: String(w.password ?? ""),
      }))
      .slice(0, 6);
    next.wifi_networks = nets;
    next.wifi_ssid = nets[0]?.ssid ?? "";
    next.wifi_password = nets[0]?.password ?? "";
  }

  if (obj.weather && typeof obj.weather === "object") {
    if (obj.weather.location !== undefined) next.weather_location = String(obj.weather.location);
    if (obj.weather.lat !== undefined) next.weather_lat = String(obj.weather.lat);
    if (obj.weather.lon !== undefined) next.weather_lon = String(obj.weather.lon);
  }

  if (obj.clockify && typeof obj.clockify === "object") {
    if (obj.clockify.api_key !== undefined) next.clockify_api_key = String(obj.clockify.api_key);
    if (obj.clockify.workspace_id !== undefined) next.clockify_workspace_id = String(obj.clockify.workspace_id);
    if (obj.clockify.user_id !== undefined) next.clockify_user_id = String(obj.clockify.user_id);
    if (obj.clockify.project_id !== undefined) next.clockify_project_id = String(obj.clockify.project_id);
    if (obj.clockify.project_name !== undefined) next.clockify_project_name = String(obj.clockify.project_name);
    if (obj.clockify.description !== undefined) next.clockify_description = String(obj.clockify.description);
    if (obj.clockify.keep_display_on !== undefined) next.clockify_keep_awake = Boolean(obj.clockify.keep_display_on);
    if (obj.clockify.merge_gap_min !== undefined) {
      next.clockify_merge_min = Math.max(0, Math.min(60, Math.round(Number(obj.clockify.merge_gap_min) || 0)));
    }
  }

  if (obj.wispr && typeof obj.wispr === "object") {
    if (obj.wispr.enabled !== undefined) next.wispr_enabled = Boolean(obj.wispr.enabled);
    if (obj.wispr.hotkey !== undefined) next.wispr_hotkey = String(obj.wispr.hotkey);
  }

  if (obj.matty && typeof obj.matty === "object") {
    const num = (v: unknown, hi: number, cur: number | undefined) => {
      const n = Number(v);
      return Number.isFinite(n) ? Math.max(0, Math.min(hi, Math.round(n))) : cur;
    };
    if (obj.matty.sound !== undefined) next.matty_sound = num(obj.matty.sound, 3, next.matty_sound);
    if (obj.matty.hat !== undefined) next.matty_hat = num(obj.matty.hat, 6, next.matty_hat);
    if (obj.matty.color !== undefined) next.matty_color = num(obj.matty.color, 6, next.matty_color);
    if (obj.matty.treat !== undefined) next.matty_item = num(obj.matty.treat, 4, next.matty_item);
    if (obj.matty.time !== undefined) next.matty_time = num(obj.matty.time, 4, next.matty_time);
    if (obj.matty.weather !== undefined) next.matty_weather = num(obj.matty.weather, 6, next.matty_weather);
    if (obj.matty.events !== undefined) next.matty_events = num(obj.matty.events, 2, next.matty_events);
  }

  if (Array.isArray(obj.apps)) {
    next.enabled_apps = obj.apps.filter((a: unknown): a is StickAppId =>
      typeof a === "string" && (ALL_STICK_APPS as string[]).includes(a)
    );
  }

  return next;
}
