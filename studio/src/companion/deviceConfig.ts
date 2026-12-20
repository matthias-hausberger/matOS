import { ALL_STICK_APPS, DeviceConfig, StickAppId } from "../components/settings/types";

// Port of server/config_store.py (build_device_push_payload / normalize_pulled_device_config) for Bluetooth and USB-C.

export const DEFAULT_DEVICE_CONFIG: DeviceConfig = {
  wifi_ssid: "",
  wifi_password: "",
  wifi_networks: [],
  ota_url: "",
  clockify_api_key: "",
  clockify_workspace_id: "",
  clockify_user_id: "",
  clockify_project_id: "",
  clockify_project_name: "No Project",
  clockify_description: "Working on M5StickS3",
  weather_location: "Vienna",
  weather_lat: "48.2082",
  weather_lon: "16.3738",
  device_ip: "",
  display_shake_wake: false,
  clockify_keep_awake: false,
  clockify_merge_min: 5,
  display_off_bat_s: 60,
  auto_off_bat_s: 300,
  display_off_usb_s: 300,
  auto_off_usb_s: 0,
  charge_limit_pct: 100,
  display_brightness_pct: 80,
  radio_wifi: true,
  radio_ble: true,
  wispr_enabled: false,
  wispr_hotkey: "fn",
  enabled_apps: [...ALL_STICK_APPS],
  matty_hat: 0,
  matty_color: 0,
  matty_item: 0,
  matty_sound: 1,
  matty_time: 0,
  matty_weather: 0,
  matty_events: 1,
};

const MATTY_MAX: Record<string, number> = {
  matty_hat: 6,
  matty_color: 6,
  matty_item: 4,
  matty_sound: 3,
  matty_time: 4,
  matty_weather: 6,
  matty_events: 2,
};

const PUSH_KEYS = [
  "wifi_ssid",
  "wifi_password",
  "clockify_api_key",
  "clockify_workspace_id",
  "clockify_user_id",
  "clockify_project_id",
  "clockify_project_name",
  "clockify_description",
  "weather_location",
  "weather_lat",
  "weather_lon",
  "display_shake_wake",
  "clockify_keep_awake",
  "clockify_merge_min",
  "display_off_bat_s",
  "auto_off_bat_s",
  "display_off_usb_s",
  "auto_off_usb_s",
  "charge_limit_pct",
  "display_brightness_pct",
  "radio_wifi",
  "radio_ble",
  "wispr_enabled",
  "wispr_hotkey",
  "enabled_apps",
  "update_channel",
  ...Object.keys(MATTY_MAX),
];

const APP_BITS: [number, StickAppId][] = [
  [1 << 0, "clockify"],
  [1 << 1, "weather"],
  [1 << 2, "mic_ptt"],
  [1 << 3, "imu"],
  [1 << 4, "walkie"],
  [1 << 5, "games"],
  [1 << 6, "pomodoro"],
  [1 << 7, "matty"],
];

function normalizeApps(raw: unknown): StickAppId[] {
  if (typeof raw === "number") return APP_BITS.filter(([bit]) => raw & bit).map(([, id]) => id);
  if (Array.isArray(raw)) {
    const out: StickAppId[] = [];
    for (const item of raw) {
      const s = String(item).trim().toLowerCase() as StickAppId;
      if (ALL_STICK_APPS.includes(s) && !out.includes(s)) out.push(s);
    }
    return out;
  }
  return [...ALL_STICK_APPS];
}

/** The JSON accepted identically over Bluetooth (CTRL characteristic) and USB-C (`@MATOS_CFG`). */
export function buildPushPayload(
  src: Partial<DeviceConfig>,
  pairToken?: string | null,
  extra?: Record<string, unknown>
): Record<string, unknown> {
  const payload: Record<string, unknown> = {};
  const rec = src as Record<string, unknown>;
  for (const k of PUSH_KEYS) {
    if (rec[k] !== undefined && rec[k] !== null) payload[k] = rec[k];
  }
  // Always send the full Wi-Fi priority list so the stick mirrors it exactly (no hidden old networks)
  if (Array.isArray(src.wifi_networks)) {
    const list = src.wifi_networks
      .map((w) => ({ ssid: String(w.ssid || "").trim(), password: String(w.password || "") }))
      .filter((w) => w.ssid)
      .slice(0, 6);
    payload.wifi_list = JSON.stringify(list);
    payload.wifi_replace = true;
    payload.wifi_ssid = list[0]?.ssid ?? "";
    payload.wifi_password = list[0]?.password ?? "";
  }
  if (pairToken) payload.pair_token = pairToken;
  if (extra) Object.assign(payload, extra);
  return payload;
}

const clampInt = (v: unknown, lo: number, hi: number) => Math.max(lo, Math.min(hi, Math.trunc(Number(v))));

/** Maps the stick's config JSON onto DeviceConfig. Secrets the stick hides (e.g. Wi-Fi passwords) come from `base`. */
export function normalizePulledConfig(raw: Record<string, unknown>, base: DeviceConfig): DeviceConfig {
  const out: DeviceConfig = { ...base };
  const knownPw = new Map((base.wifi_networks || []).map((w) => [w.ssid, w.password]));

  const wl = raw.wifi_list;
  if (typeof wl === "string" && wl.trim().startsWith("[")) {
    try {
      const parsed = JSON.parse(wl) as { ssid?: unknown; password?: unknown }[];
      const nets = parsed
        .map((w) => {
          const ssid = String(w?.ssid ?? "").trim();
          const pw = String(w?.password ?? "");
          return { ssid, password: pw || knownPw.get(ssid) || "" };
        })
        .filter((w) => w.ssid)
        .slice(0, 6);
      out.wifi_networks = nets;
      out.wifi_ssid = nets[0]?.ssid ?? "";
      out.wifi_password = nets[0]?.password ?? "";
    } catch {
      // keep base list
    }
  } else if (typeof raw.wifi_ssid === "string") {
    const ssid = raw.wifi_ssid.trim();
    const pw = String(raw.wifi_password || knownPw.get(ssid) || "");
    out.wifi_ssid = ssid;
    out.wifi_password = pw;
    out.wifi_networks = ssid ? [{ ssid, password: pw }] : [];
  }

  for (const k of [
    "clockify_workspace_id",
    "clockify_user_id",
    "clockify_project_id",
    "clockify_project_name",
    "clockify_description",
    "weather_location",
    "weather_lat",
    "weather_lon",
    "ota_url",
  ] as const) {
    if (raw[k] !== undefined && raw[k] !== null) out[k] = String(raw[k]);
  }
  if (typeof raw.clockify_api_key === "string" && raw.clockify_api_key) out.clockify_api_key = raw.clockify_api_key;

  for (const k of ["display_shake_wake", "clockify_keep_awake", "wispr_enabled", "radio_wifi", "radio_ble"] as const) {
    if (typeof raw[k] === "boolean") out[k] = raw[k] as boolean;
  }
  if (typeof raw.wispr_hotkey === "string" && raw.wispr_hotkey) out.wispr_hotkey = raw.wispr_hotkey;
  if (typeof raw.clockify_merge_min === "number") out.clockify_merge_min = clampInt(raw.clockify_merge_min, 0, 60);
  for (const [k, hi] of Object.entries(MATTY_MAX)) {
    if (typeof raw[k] === "number") (out as unknown as Record<string, number>)[k] = clampInt(raw[k], 0, hi);
  }
  for (const k of ["display_off_bat_s", "auto_off_bat_s", "display_off_usb_s", "auto_off_usb_s"] as const) {
    if (typeof raw[k] === "number") out[k] = clampInt(raw[k], 0, 14400);
  }
  if (typeof raw.charge_limit_pct === "number") out.charge_limit_pct = clampInt(raw.charge_limit_pct, 50, 100);
  if (typeof raw.display_brightness_pct === "number")
    out.display_brightness_pct = clampInt(raw.display_brightness_pct, 10, 100);
  if (raw.enabled_apps !== undefined && raw.enabled_apps !== null) out.enabled_apps = normalizeApps(raw.enabled_apps);
  if (raw.update_channel === "stable" || raw.update_channel === "beta" || raw.update_channel === "alpha")
    out.update_channel = raw.update_channel;
  return out;
}

const cacheKey = (deviceId: string) => `matos.config.${deviceId}`;

/** Last settings seen for a stick, so hidden secrets (Wi-Fi passwords) survive the next read. */
export function loadCachedConfig(deviceId: string): DeviceConfig {
  try {
    const raw = localStorage.getItem(cacheKey(deviceId));
    if (raw) return { ...DEFAULT_DEVICE_CONFIG, ...(JSON.parse(raw) as Partial<DeviceConfig>) };
  } catch {
    // fall through
  }
  return { ...DEFAULT_DEVICE_CONFIG };
}

export function saveCachedConfig(deviceId: string, cfg: DeviceConfig) {
  try {
    localStorage.setItem(cacheKey(deviceId), JSON.stringify(cfg));
  } catch {
    // storage full or disabled
  }
}

export function forgetCachedConfig(deviceId: string) {
  localStorage.removeItem(cacheKey(deviceId));
}
