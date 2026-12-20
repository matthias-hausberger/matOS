import { useCallback, useEffect, useRef, useState } from "react";
import type { ConfigTransport } from "../../companion/useCompanion";
import { DiscoveredDevice } from "../../types";
import { DeviceConfig } from "./types";

type Keys = (keyof DeviceConfig)[];

// Grouped config keys by category (used for dirty indicators & minimal-diff pushes)
export const POWER_DISPLAY_KEYS: Keys = [
  "display_off_bat_s",
  "auto_off_bat_s",
  "display_off_usb_s",
  "auto_off_usb_s",
  "charge_limit_pct",
  "display_brightness_pct",
  "display_shake_wake",
];
export const RADIO_KEYS: Keys = ["radio_wifi", "radio_ble"];
export const WIFI_KEYS: Keys = ["wifi_ssid", "wifi_password", "wifi_networks"];
export const CONNECTIVITY_KEYS: Keys = [...RADIO_KEYS, ...WIFI_KEYS];
export const WEATHER_KEYS: Keys = ["weather_location", "weather_lat", "weather_lon"];
export const CLOCKIFY_KEYS: Keys = [
  "clockify_api_key",
  "clockify_workspace_id",
  "clockify_user_id",
  "clockify_project_id",
  "clockify_project_name",
  "clockify_description",
  "clockify_keep_awake",
  "clockify_merge_min",
];
export const WISPR_KEYS: Keys = ["wispr_enabled", "wispr_hotkey"];
export const APPS_KEYS: Keys = ["enabled_apps"];
export const MATTY_KEYS: Keys = ["matty_sound", "matty_hat", "matty_color", "matty_item", "matty_time", "matty_weather", "matty_events"];
export const UPDATE_KEYS: Keys = ["update_channel"];
export const ALL_KEYS: Keys = [
  ...POWER_DISPLAY_KEYS,
  ...CONNECTIVITY_KEYS,
  ...WEATHER_KEYS,
  ...CLOCKIFY_KEYS,
  ...WISPR_KEYS,
  ...APPS_KEYS,
  ...MATTY_KEYS,
  ...UPDATE_KEYS,
];

export const CONFIG_KEY_LABELS: Record<keyof DeviceConfig, string> = {
  display_off_bat_s: "Display Off (Battery)",
  auto_off_bat_s: "Auto-Off (Battery)",
  display_off_usb_s: "Display Off (USB-C)",
  auto_off_usb_s: "Auto-Off (USB-C)",
  charge_limit_pct: "Charge Limit",
  display_brightness_pct: "Brightness",
  display_shake_wake: "Shake to Wake",
  radio_wifi: "Wi-Fi Radio",
  radio_ble: "BLE Radio",
  wifi_ssid: "Wi-Fi Network",
  wifi_password: "Wi-Fi Password",
  wifi_networks: "Wi-Fi Networks",
  ota_url: "OTA URL",
  device_ip: "Device IP",
  weather_location: "Weather City",
  weather_lat: "Weather Latitude",
  weather_lon: "Weather Longitude",
  clockify_api_key: "Clockify API Key",
  clockify_workspace_id: "Clockify Workspace",
  clockify_user_id: "Clockify User",
  clockify_project_id: "Clockify Project",
  clockify_project_name: "Clockify Project",
  clockify_description: "Clockify Description",
  clockify_keep_awake: "Clockify Keep Awake",
  clockify_merge_min: "Clockify Merge Gap",
  wispr_enabled: "Wispr Flow",
  wispr_hotkey: "Wispr Hotkey",
  enabled_apps: "Apps & Tools",
  matty_sound: "Matty Sound",
  matty_hat: "Matty Hat",
  matty_color: "Matty Color",
  matty_item: "Matty Treat",
  matty_time: "Matty Time",
  matty_weather: "Matty Weather",
  matty_events: "Matty Events",
  update_channel: "Update Channel",
};

function pick(cfg: DeviceConfig, keys: Keys): Partial<DeviceConfig> {
  const out: Record<string, unknown> = {};
  for (const k of keys) if (cfg[k] !== undefined) out[k] = cfg[k];
  return out as Partial<DeviceConfig>;
}

function keyChanged(a: DeviceConfig, b: DeviceConfig, k: keyof DeviceConfig): boolean {
  return JSON.stringify(a[k]) !== JSON.stringify(b[k]);
}

function sameKeys(a: DeviceConfig, b: DeviceConfig, keys: Keys): boolean {
  return keys.every((k) => !keyChanged(a, b, k));
}

/** Deterministic fingerprint of all synced device settings to detect genuine on-stick changes. */
export function configFingerprint(cfg: DeviceConfig): string {
  const ordered: Record<string, unknown> = {};
  for (const k of ALL_KEYS) {
    ordered[k] = cfg[k] ?? null;
  }
  return JSON.stringify(ordered);
}

export interface ConfigConflict {
  remoteCfg: DeviceConfig;
  remoteFp: string;
  remoteSource: string;
  remoteChangedKeys: (keyof DeviceConfig)[];
  localChangedKeys: (keyof DeviceConfig)[];
  overlappingKeys: (keyof DeviceConfig)[];
  detectedAt: number;
}

let mattyTestSeq = 0; // makes every test command a new value for the stick

export type SaveState = "idle" | "saving" | "saved";

/** One shared live config for the selected stick/emulator; uses config fingerprinting to prevent accidental overwrites on reconnect. */
export function useDeviceConfig(selectedDevice: DiscoveredDevice | null, transport: ConfigTransport | null) {
  const [cfg, setCfg] = useState<DeviceConfig | null>(null);
  const [saved, setSaved] = useState<DeviceConfig | null>(null);
  const [conflict, setConflict] = useState<ConfigConflict | null>(null);

  const cfgRef = useRef<DeviceConfig | null>(null);
  const savedRef = useRef<DeviceConfig | null>(null);
  const selectedDeviceRef = useRef<DiscoveredDevice | null>(selectedDevice);
  const transportRef = useRef<ConfigTransport | null>(transport);
  const lastRemoteFpRef = useRef<string | null>(null);
  const activeDeviceIdRef = useRef<string | null>(null);
  const pullSeqRef = useRef<number>(0);

  cfgRef.current = cfg;
  savedRef.current = saved;
  selectedDeviceRef.current = selectedDevice;
  transportRef.current = transport;

  const [syncing, setSyncing] = useState(false);
  const [syncSource, setSyncSource] = useState<string | null>(null);
  const [saveStates, setSaveStates] = useState<Record<string, SaveState>>({});
  const [errorMsg, setErrorMsg] = useState<string | null>(null);
  const lastSavedAtRef = useRef<number>(0);

  const deviceId = selectedDevice?.id ?? null;
  const deviceOnline = Boolean(selectedDevice?.online);
  const isEmulator = !selectedDevice || selectedDevice.kind === "emulator";
  const canSave = Boolean(transport?.canSave);
  const transportKey = transport?.key ?? null;

  const isDirty = useCallback(
    (keys: Keys = ALL_KEYS) => (cfg && saved ? !sameKeys(cfg, saved, keys) : false),
    [cfg, saved]
  );

  const getDirtyKeys = useCallback(
    (keys: Keys = ALL_KEYS): Keys => {
      if (!cfg || !saved) return [];
      const changed = keys.filter((k) => keyChanged(cfg, saved, k));
      // Keep Wi-Fi primary fields + list atomic when any Wi-Fi key changed
      if (changed.some((k) => WIFI_KEYS.includes(k))) {
        const set = new Set<keyof DeviceConfig>([...changed, ...WIFI_KEYS]);
        return Array.from(set);
      }
      return changed;
    },
    [cfg, saved]
  );

  const dirtyCount = useCallback(
    (keys: Keys = ALL_KEYS): number => {
      if (!cfg || !saved) return 0;
      const changed = keys.filter((k) => keyChanged(cfg, saved, k));
      let count = 0;
      let sawWifi = false;
      for (const k of changed) {
        if (WIFI_KEYS.includes(k)) {
          if (!sawWifi) {
            sawWifi = true;
            count += 1;
          }
        } else {
          count += 1;
        }
      }
      return count;
    },
    [cfg, saved]
  );

  /**
   * Pull config from device without ever silently overwriting unsaved user edits:
   * - If the stick's config fingerprint is unchanged -> do nothing (preserve local edits).
   * - If the stick's config fingerprint genuinely changed while user has unsaved edits -> raise `conflict` for user choice.
   */
  const pull = useCallback(async (userTriggered = false, initialLoad = false) => {
    const dev = selectedDeviceRef.current;
    const tr = transportRef.current;
    if (!dev || !tr) return;
    if (!userTriggered && !initialLoad && Date.now() - lastSavedAtRef.current < 5000) return;

    const reqDeviceId = dev.id;
    const seq = ++pullSeqRef.current;
    setSyncing(true);
    try {
      const data = await tr.pull();
      if (!data?.config) return;
      // Ignore stale responses if user switched devices or a newer pull/save already ran
      if (activeDeviceIdRef.current !== reqDeviceId || pullSeqRef.current !== seq) return;

      const remoteCfg = data.config;
      const remoteSource = data.source;
      const remoteFp = configFingerprint(remoteCfg);
      const curCfg = cfgRef.current;
      const curSaved = savedRef.current;

      // First load for this device (no local state yet)
      if (initialLoad || !curCfg || !curSaved) {
        lastRemoteFpRef.current = remoteFp;
        setCfg(remoteCfg);
        setSaved(remoteCfg);
        setSyncSource(remoteSource);
        setConflict(null);
        return;
      }

      // Stick fingerprint unchanged -> nothing changed on the stick! Keep all user edits untouched.
      if (lastRemoteFpRef.current === remoteFp) {
        setSyncSource(remoteSource);
        setConflict(null);
        return;
      }

      // Stick config actually changed since last sync!
      const localChangedKeys = ALL_KEYS.filter((k) => keyChanged(curCfg, curSaved, k));
      if (localChangedKeys.length === 0) {
        // Safe to apply automatically because user has no unsaved edits
        lastRemoteFpRef.current = remoteFp;
        setCfg(remoteCfg);
        setSaved(remoteCfg);
        setSyncSource(remoteSource);
        setConflict(null);
        return;
      }

      // User has unsaved edits AND stick changed -> NEVER overwrite automatically; ask user how to resolve!
      const remoteChangedKeys = ALL_KEYS.filter((k) => keyChanged(remoteCfg, curSaved, k));
      const overlappingKeys = localChangedKeys.filter((k) => remoteChangedKeys.includes(k));
      setSyncSource(remoteSource);
      setConflict({
        remoteCfg,
        remoteFp,
        remoteSource,
        remoteChangedKeys,
        localChangedKeys,
        overlappingKeys,
        detectedAt: Date.now(),
      });
    } catch (e) {
      // Also report a failed first load: without settings the card would otherwise spin forever
      if (userTriggered || !cfgRef.current) setErrorMsg(e instanceof Error ? e.message : String(e));
    } finally {
      if (pullSeqRef.current === seq) {
        setSyncing(false);
      }
    }
  }, []);

  // Load ONLY when the selected device ID actually changes (NOT on reconnect / battery / transport updates!)
  useEffect(() => {
    activeDeviceIdRef.current = deviceId;
    lastRemoteFpRef.current = null;
    setErrorMsg(null);
    setSaveStates({});
    setConflict(null);
    if (!deviceId) {
      setCfg(null);
      setSaved(null);
      return;
    }
    pull(false, true);

    // Non-destructive background check (never overwrites unsaved edits; skips USB-C and the local cache)
    const timer = window.setInterval(() => {
      const key = transportRef.current?.key;
      if (key === "usb" || key === "cache") return;
      pull(false, false);
    }, 12000);
    return () => window.clearInterval(timer);
  }, [deviceId, pull]);

  // A better settings source became available for the same stick (connected, paired, plugged in): re-read it
  const prevTransportKeyRef = useRef<string | null>(transportKey);
  useEffect(() => {
    const prev = prevTransportKeyRef.current;
    prevTransportKeyRef.current = transportKey;
    if (prev !== null && transportKey && transportKey !== prev && transportKey !== "cache") pull(false, false);
  }, [transportKey, pull]);

  // On stick reconnect (offline -> online for the SAME device), check fingerprint non-destructively!
  const prevOnlineRef = useRef<boolean>(deviceOnline);
  const prevOnlineDevRef = useRef<string | null>(deviceId);
  useEffect(() => {
    const sameDevice = prevOnlineDevRef.current === deviceId;
    const justReconnected = sameDevice && !prevOnlineRef.current && deviceOnline;
    prevOnlineRef.current = deviceOnline;
    prevOnlineDevRef.current = deviceId;
    if (justReconnected) {
      pull(false, false);
    }
  }, [deviceId, deviceOnline, pull]);

  /** Resolve a detected stick-vs-companion sync conflict explicitly chosen by the user. */
  const resolveConflict = useCallback((strategy: "merge" | "keep_local" | "use_remote") => {
    setConflict((cur) => {
      if (!cur) return null;
      const localCfg = cfgRef.current;
      const prevSaved = savedRef.current;
      lastRemoteFpRef.current = cur.remoteFp;

      if (strategy === "use_remote" || !localCfg || !prevSaved) {
        setCfg(cur.remoteCfg);
        setSaved(cur.remoteCfg);
        return null;
      }

      if (strategy === "merge") {
        // Keep ALL user-edited keys, take the stick's updated values for untouched keys
        const merged: DeviceConfig = { ...cur.remoteCfg };
        for (const k of cur.localChangedKeys) {
          (merged as unknown as Record<string, unknown>)[k] = localCfg[k];
        }
        setCfg(merged);
        setSaved(cur.remoteCfg);
        return null;
      }

      // "keep_local": keep current local config untouched, rebase `saved` to stick's current state so Save pushes your values
      setSaved(cur.remoteCfg);
      return null;
    });
  }, []);

  const update = useCallback((patch: Partial<DeviceConfig>) => {
    setErrorMsg(null);
    setCfg((prev) => (prev ? { ...prev, ...patch } : prev));
  }, []);

  /** Replace the whole config (used by the RAW JSON editor). */
  const replaceCfg = useCallback((next: DeviceConfig) => setCfg(next), []);

  /** Discard unsaved edits (all or for a specific key subset). */
  const discard = useCallback((keys?: Keys) => {
    setErrorMsg(null);
    setConflict(null);
    setCfg((prev) => {
      const s = savedRef.current;
      if (!s) return prev;
      if (!keys) return { ...s };
      if (!prev) return { ...s };
      return { ...prev, ...pick(s, keys) };
    });
  }, []);

  /** Push only `keys` of `source` (default: current config) to the device; other unsaved edits stay untouched. */
  const saveKeys = useCallback(
    async (id: string, keys: Keys, source?: DeviceConfig) => {
      const dev = selectedDeviceRef.current;
      const base = source ?? cfgRef.current;
      if (!dev || !canSave || !base || keys.length === 0) return;
      setSaveStates((s) => ({ ...s, [id]: "saving" }));
      setErrorMsg(null);
      try {
        const tr = transportRef.current;
        if (!tr) throw new Error("The stick is not connected.");
        const data = await tr.push(pick(base, keys));
        lastSavedAtRef.current = Date.now();
        pullSeqRef.current += 1; // invalidate any older in-flight pull
        const nextSaved: DeviceConfig = savedRef.current
          ? { ...savedRef.current, ...pick(base, keys) }
          : base;
        lastRemoteFpRef.current = configFingerprint(nextSaved);
        setSaved(nextSaved);
        if (source) setCfg(source);
        setConflict(null);
        setSyncSource(data.transport || null);
        setSaveStates((s) => ({ ...s, [id]: "saved" }));
        window.setTimeout(() => setSaveStates((s) => (s[id] === "saved" ? { ...s, [id]: "idle" } : s)), 2600);
      } catch (e) {
        setSaveStates((s) => ({ ...s, [id]: "idle" }));
        setErrorMsg(e instanceof Error ? e.message : String(e));
      }
    },
    [canSave]
  );

  /** Matty test button: a one-off command for the stick (nothing is saved). Matty has to be open on the stick. */
  const sendMattyTest = useCallback(
    async (cmd: number) => {
      const dev = selectedDeviceRef.current;
      if (!dev || !canSave) return;
      mattyTestSeq = (mattyTestSeq % 250) + 1;
      setErrorMsg(null);
      try {
        await transportRef.current?.push({}, { matty_test: cmd + 256 * mattyTestSeq });
      } catch (e) {
        setErrorMsg(e instanceof Error ? e.message : String(e));
      }
    },
    [canSave]
  );

  /** Push ONLY the currently modified keys across all categories in a single atomic request. */
  const saveDirty = useCallback(
    async (id = "all", scopeKeys: Keys = ALL_KEYS) => {
      const changed = getDirtyKeys(scopeKeys);
      if (changed.length === 0) return;
      await saveKeys(id, changed);
    },
    [getDirtyKeys, saveKeys]
  );

  return {
    cfg,
    update,
    replaceCfg,
    discard,
    pull,
    syncing,
    syncSource,
    conflict,
    resolveConflict,
    isDirty,
    getDirtyKeys,
    dirtyCount,
    saveKeys,
    sendMattyTest,
    saveDirty,
    saveStates,
    errorMsg,
    setErrorMsg,
    canSave,
    isEmulator,
    selectedDevice,
  };
}

export type DeviceConfigApi = ReturnType<typeof useDeviceConfig>;
