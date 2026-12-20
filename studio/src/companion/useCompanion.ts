import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import type { DeviceConfig } from "../components/settings/types";
import type {
  CompanionAudioStatus,
  DiscoveredDevice,
  MatosStatus,
  PairingState,
  ReleaseChannel,
} from "../types";
import { ble, BleState } from "./ble";
import {
  buildPushPayload,
  DEFAULT_DEVICE_CONFIG,
  forgetCachedConfig,
  loadCachedConfig,
  normalizePulledConfig,
  saveCachedConfig,
} from "./deviceConfig";
import { COMPANION_VERSION, IS_WEB, MAX_FW_VERSION, MIN_FW_VERSION } from "./env";
import { useBleState, useSerialState } from "./hooks";
import { EMPTY_PTT, PttStatus, useBlePtt } from "./ptt";
import { downloadAsset, FirmwareRelease, isRemoteChannel, latestFor, loadReleases, needsChange, RemoteChannel } from "./releases";
import { serial, SerialState } from "./serial";
import { allTokens, getToken, newToken, removeToken, setToken } from "./tokens";

/** What local development (the Python server) adds: Wi-Fi sticks, the emulator, local builds and Wispr. */
export interface LocalServer {
  devices: DiscoveredDevice[];
  pairing: PairingState | null;
  matos: MatosStatus | null;
  audio: CompanionAudioStatus | null;
  buildingMatos: boolean;
  scanning: boolean;
  scan: () => Promise<void>;
  refresh: () => Promise<void>;
  buildMatos: () => Promise<void>;
  checkRelease: () => Promise<void>;
  setReleaseChannel: (channel: ReleaseChannel) => Promise<void>;
}

export interface ConfigTransport {
  /** Where settings are read from right now: "usb" | "server" | "ble" | "cache" */
  key: string;
  canSave: boolean;
  pull: () => Promise<{ config: DeviceConfig; source: string } | null>;
  push: (partial: Partial<DeviceConfig>, extra?: Record<string, unknown>) => Promise<{ transport: string }>;
}

export interface FlashResult {
  ok: boolean;
  provisioned: boolean;
  deviceId: string | null;
  preservedSettings: boolean;
}

export interface UpdateResult {
  transport: string;
  version: string;
}

const USB_UNKNOWN = "usb-stick";
const WEB_STUDIO_NAME = "MatOS Companion";
const CHANNEL_KEY = "matos.releaseChannel";
const DEVICE_KEY = "matos.lastDeviceId";
/** Local development: sticks the user connected over Wi-Fi (no automatic connections). */
const WIFI_LINKS_KEY = "matos.wifiLinks";

function loadWifiLinks(): string[] {
  try {
    const v = JSON.parse(localStorage.getItem(WIFI_LINKS_KEY) || "[]");
    return Array.isArray(v) ? v.filter((x): x is string => typeof x === "string") : [];
  } catch {
    return [];
  }
}
const MONITOR_KEY = "matos.pttMonitor";

async function api<T>(path: string, init?: RequestInit): Promise<T> {
  const r = await fetch(path, init);
  const data = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error((data as { detail?: string }).detail || `${path} failed (${r.status})`);
  return data as T;
}

const postJson = <T,>(path: string, body: unknown) =>
  api<T>(path, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });

function stamp(line: string) {
  return `[${new Date().toLocaleTimeString("en-GB")}] ${line}`;
}

function sleep(ms: number) {
  return new Promise((r) => window.setTimeout(r, ms));
}

function browserDevices(bleState: BleState, serialState: SerialState, tokens: Record<string, string>): DiscoveredDevice[] {
  const bleName = bleState.status !== "idle" ? bleState.name : null;
  const usbId = serialState.status !== "idle" ? serialState.deviceId ?? USB_UNKNOWN : null;
  // Sticks paired in this browser stay listed while offline, so they can be connected again
  const ids = [...new Set([usbId, bleName, ...Object.keys(tokens)].filter((x): x is string => Boolean(x)))];
  return ids.map((id) => {
    const usb = id === usbId && serialState.status === "open";
    const bleUp = id === bleName && bleState.status === "connected";
    // A short Bluetooth drop (the stick's radio was busy) is not "offline": keep the page instead of flickering
    const bleRetrying = id === bleName && bleState.status === "reconnecting";
    const transports = [...(usb ? ["usb"] : []), ...(bleUp ? ["ble"] : [])];
    return {
      id,
      name: id === USB_UNKNOWN ? "USB-C stick" : id,
      kind: "hardware",
      online: usb || bleUp || bleRetrying,
      paired: Boolean(tokens[id]),
      transports,
      active_transport: usb ? "usb" : bleUp ? "ble" : null,
      ip: null,
      ssid: null,
      version: (id === usbId ? serialState.version : null) || (id === bleName ? bleState.version : null) || "",
      battery_pct: null,
      usb,
      ble_address: id === bleName ? id : null,
      ble_connected: bleUp,
      usb_port: usb ? "USB-C" : null,
      last_seen: Date.now(),
    };
  });
}

function mergeDevices(server: DiscoveredDevice[], browser: DiscoveredDevice[]): DiscoveredDevice[] {
  const out = server.map((d) => ({ ...d }));
  for (const b of browser) {
    const s = out.find((d) => d.id === b.id);
    if (!s) {
      out.unshift(b);
      continue;
    }
    s.transports = [...new Set([...b.transports, ...s.transports])];
    s.online = s.online || b.online;
    s.paired = s.paired || b.paired;
    s.version = b.version || s.version;
    s.usb = b.usb;
    s.usb_port = b.usb_port;
    s.ble_address = b.ble_address;
    s.ble_connected = b.ble_connected;
    s.active_transport = b.usb ? "usb" : s.ip && s.transports.includes("wifi") ? "wifi" : b.ble_connected ? "ble" : s.active_transport;
  }
  return out;
}

function webMatosStatus(channel: RemoteChannel, latest: FirmwareRelease | null): MatosStatus {
  return {
    companion_version: COMPANION_VERSION,
    min_compat_fw_version: MIN_FW_VERSION,
    max_compat_fw_version: MAX_FW_VERSION,
    idf_installed: false,
    idf_path: null,
    project_dir: "",
    firmware_source: "release",
    release_repo: "matthias-hausberger/matOS",
    release_channel: channel,
    use_local_build: false,
    latest_release_version: latest?.version ?? null,
    latest_release_channel: latest ? channel : null,
    latest_release_url: latest?.html_url ?? null,
    release_update_available: false,
    merged_bin_ready: Boolean(latest),
    merged_filename: latest?.full.file ?? null,
    ota_ready: Boolean(latest),
    ota_size: latest?.ota.size ?? 0,
    ota_sha: latest?.ota.sha256.slice(0, 8) ?? null,
    ota_built_at: null,
    ota_urls: { emulator: "", lan: "" },
  };
}

function mergePtt(ble: PttStatus, server: CompanionAudioStatus | null): PttStatus {
  if (!server) return ble;
  const serverStatus: PttStatus = {
    ...EMPTY_PTT,
    ptt_active: server.ptt_active,
    active_source: server.active_source,
    sample_rate: server.sample_rate,
    rms_level: server.rms_level,
    wave_history: server.wave_history ?? EMPTY_PTT.wave_history,
    packets_received: server.packets_received,
    bytes_received: server.bytes_received,
    has_recording: server.has_recording,
    recording_duration_s: server.recording_duration_s,
    recording_at: server.recording_at,
    recording_url: server.has_recording ? `/api/companion/recording.wav?t=${server.recording_at ?? 0}` : null,
  };
  if (serverStatus.ptt_active) return serverStatus;
  if (ble.ptt_active) return ble;
  return (serverStatus.recording_at ?? 0) > (ble.recording_at ?? 0) ? serverStatus : ble;
}

export function useCompanion(local: LocalServer | null) {
  const bleState = useBleState();
  useEffect(() => {
    void ble.restore();
  }, []);
  const serialState = useSerialState();
  const [tokens, setTokens] = useState<Record<string, string>>(() => allTokens());
  const [selectedId, setSelectedId] = useState<string>(() => localStorage.getItem(DEVICE_KEY) || "");
  const [channel, setChannelState] = useState<RemoteChannel>(
    () => (localStorage.getItem(CHANNEL_KEY) as RemoteChannel) || "stable"
  );
  const [releases, setReleases] = useState<FirmwareRelease[]>([]);
  const [releasesError, setReleasesError] = useState<string | null>(null);
  const [otaLogs, setOtaLogs] = useState<string[]>([]);
  const [flashLogs, setFlashLogs] = useState<string[]>([]);
  const [flashProgress, setFlashProgress] = useState<number | null>(null);
  const [monitorEnabled, setMonitorEnabled] = useState(() => localStorage.getItem(MONITOR_KEY) === "1");
  const localRef = useRef(local);
  localRef.current = local;

  const refreshTokens = useCallback(() => setTokens(allTokens()), []);
  const [wifiLinks, setWifiLinks] = useState<string[]>(loadWifiLinks);
  const setWifiLink = useCallback((id: string, on: boolean) => {
    setWifiLinks((prev) => {
      const next = on ? [...new Set([...prev, id])] : prev.filter((x) => x !== id);
      localStorage.setItem(WIFI_LINKS_KEY, JSON.stringify(next));
      return next;
    });
  }, []);
  const appendOtaLog = useCallback((line: string) => setOtaLogs((p) => [...p.slice(-200), stamp(line)]), []);
  const appendFlashLog = useCallback((line: string) => setFlashLogs((p) => [...p.slice(-300), line]), []);
  /** Local development: build output of the server goes to both logs (a build can precede an update or a flash). */
  const appendBuildLog = useCallback((line: string) => {
    setFlashLogs((p) => [...p.slice(-300), line]);
    setOtaLogs((p) => [...p.slice(-200), line]);
  }, []);

  // Local development: share pairing tokens with the server (it needs them for Wi-Fi)
  const serverTokensLoaded = useRef(false);
  useEffect(() => {
    if (!local || serverTokensLoaded.current) return;
    serverTokensLoaded.current = true;
    api<{ tokens: Record<string, string> }>("/api/pair/tokens")
      .then(({ tokens: server }) => {
        for (const [id, tok] of Object.entries(server || {})) if (!getToken(id)) setToken(id, tok);
        refreshTokens();
      })
      .catch(() => {});
  }, [local, refreshTokens]);

  const loadWebReleases = useCallback(async () => {
    try {
      setReleases(await loadReleases());
      setReleasesError(null);
    } catch (e) {
      setReleasesError(e instanceof Error ? e.message : String(e));
    }
  }, []);

  useEffect(() => {
    if (IS_WEB) void loadWebReleases();
  }, [loadWebReleases]);

  const latestRelease = useMemo(() => latestFor(releases, channel), [releases, channel]);
  const matos: MatosStatus | null = IS_WEB ? webMatosStatus(channel, latestRelease) : local?.matos ?? null;

  const devices = useMemo(() => {
    const fromBrowser = browserDevices(bleState, serialState, tokens);
    if (!local) return fromBrowser;
    const server = local.devices.map((d) => {
      const out = { ...d, paired: Boolean(d.paired || tokens[d.id]) };
      // Hardware on the LAN is only used once the user connected it over Wi-Fi
      if (d.kind === "hardware" && d.transports.includes("wifi") && !wifiLinks.includes(d.id)) {
        out.transports = d.transports.filter((t) => t !== "wifi");
        out.online = out.transports.length > 0;
        if (out.active_transport === "wifi") out.active_transport = null;
      }
      return out;
    });
    const known = new Set(server.map((d) => d.id));
    return mergeDevices(server, fromBrowser.filter((d) => d.online || !known.has(d.id)));
  }, [bleState, serialState, tokens, local, wifiLinks]);

  /** Local development: the stick announces itself on the LAN and can be connected over Wi-Fi. */
  const wifiReachable = (id: string) =>
    Boolean(local?.devices.some((d) => d.id === id && d.kind === "hardware" && d.ip && d.transports.includes("wifi")));
  const isWifiFor = (id: string) => wifiLinks.includes(id) && wifiReachable(id);

  const hardware = devices.filter((d) => d.kind === "hardware" || (d.kind === "emulator" && d.online));
  const selectedDevice =
    hardware.find((d) => d.id === selectedId) ??
    hardware.find((d) => d.kind === "hardware" && d.online) ??
    hardware.find((d) => d.kind === "hardware") ??
    null;

  const selectDevice = useCallback((id: string) => {
    setSelectedId(id);
    if (id && id !== "emulator") localStorage.setItem(DEVICE_KEY, id);
  }, []);

  // Select a stick as soon as it gets connected in this browser
  useEffect(() => {
    if (bleState.status === "connected" && bleState.name) selectDevice(bleState.name);
  }, [bleState.status, bleState.name, selectDevice]);
  useEffect(() => {
    if (serialState.status === "open" && serialState.deviceId) selectDevice(serialState.deviceId);
  }, [serialState.status, serialState.deviceId, selectDevice]);

  const isBleFor = (id: string) => bleState.status === "connected" && bleState.name === id;
  const isUsbFor = (id: string) =>
    serialState.status === "open" && (serialState.deviceId ?? USB_UNKNOWN) === id;
  const hasWifi = (d: DiscoveredDevice) => Boolean(local && d.ip && d.transports.includes("wifi"));

  const studioInfo = () => {
    const s = localRef.current?.pairing?.studio;
    return s
      ? { studio: s.name, studio_name: s.name, host: s.host, port: s.port, audio_port: s.audio_port }
      : { studio: WEB_STUDIO_NAME, studio_name: WEB_STUDIO_NAME, host: "", port: 0, audio_port: 0 };
  };

  const rememberToken = async (id: string, name: string, token: string) => {
    setToken(id, token);
    refreshTokens();
    if (localRef.current) {
      await postJson("/api/pair/record", { device_id: id, name, token }).catch(() => {});
      await localRef.current.refresh();
    }
  };

  // --- Connections ---

  const connectBluetooth = useCallback(async (name?: string) => {
    try {
      await ble.connect(name);
    } catch (e) {
      if (e instanceof DOMException && e.name === "NotFoundError") return; // picker closed
      throw e;
    }
  }, []);

  const connectUsb = useCallback(async () => {
    try {
      await serial.choose();
    } catch (e) {
      if (e instanceof DOMException && e.name === "NotFoundError") return; // picker closed
      throw e;
    }
  }, []);

  // --- Pairing ---

  const pairWithPin = async (deviceId: string, pin: string) => {
    const l = localRef.current;
    const pending = l?.pairing?.pending.some((p) => p.id === deviceId);
    if (l && pending && !isBleFor(deviceId)) {
      await postJson("/api/pair/approve", { device_id: deviceId, code: pin });
      const { tokens: server } = await api<{ tokens: Record<string, string> }>("/api/pair/tokens");
      if (server[deviceId]) setToken(deviceId, server[deviceId]);
      refreshTokens();
      await l.refresh();
      return;
    }
    if (!isBleFor(deviceId)) throw new Error("Connect the stick over Bluetooth first.");
    const token = newToken();
    try {
      await ble.sendJson({ cmd: "pair", code: pin, token, ...studioInfo() });
    } catch {
      throw new Error("Wrong PIN, or Settings → Studio → Pairing is not open on the stick.");
    }
    await rememberToken(deviceId, deviceId, token);
  };

  /** USB-C is physical access: the stick accepts a new pairing token without a PIN. */
  const pairOverUsb = async (deviceId: string) => {
    if (!isUsbFor(deviceId) || deviceId === USB_UNKNOWN) throw new Error("Connect the stick over USB-C first.");
    const token = getToken(deviceId) || newToken();
    const s = studioInfo();
    await serial.writeConfig({
      pair_token: token,
      studio_name: s.studio_name,
      ...(s.host ? { companion_host: s.host, companion_port: s.port, companion_audio_port: s.audio_port } : {}),
    });
    await rememberToken(deviceId, deviceId, token);
  };

  const rejectPair = async (deviceId: string) => {
    await postJson("/api/pair/reject", { device_id: deviceId, code: "" });
    await localRef.current?.refresh();
  };

  const forget = async (deviceId: string) => {
    removeToken(deviceId);
    forgetCachedConfig(deviceId);
    refreshTokens();
    if (bleState.name === deviceId) await ble.disconnect();
    if ((serialState.deviceId ?? USB_UNKNOWN) === deviceId) await serial.forget();
    if (localRef.current) {
      await postJson("/api/devices/forget", { device_id: deviceId, code: "" }).catch(() => {});
      await localRef.current.refresh();
    }
  };

  // --- Settings (USB-C > Wi-Fi via local server > Bluetooth) ---

  const configTransport: ConfigTransport | null = useMemo(() => {
    const dev = selectedDevice;
    if (!dev) return null;
    const id = dev.id;
    const isEmu = dev.kind === "emulator";
    const usb = !isEmu && isUsbFor(id);
    const wifi = !isEmu && hasWifi(dev);
    const bleUp = !isEmu && isBleFor(id);
    const token = tokens[id] ?? null;
    const viaServer = Boolean(local) && (isEmu || (!usb && wifi));
    const bleRead = bleUp && Boolean(token) && bleState.canReadConfig;

    return {
      key: usb ? "usb" : viaServer ? "server" : bleRead ? "ble" : "cache",
      canSave: isEmu ? dev.online : usb || wifi || (bleUp && Boolean(token)),
      pull: async () => {
        const base = loadCachedConfig(id);
        if (usb) {
          const cfg = normalizePulledConfig(await serial.readConfig(), base);
          saveCachedConfig(id, cfg);
          return { config: cfg, source: "usb" };
        }
        if (viaServer) {
          const data = await api<{ config: DeviceConfig; source: string }>(
            `/api/config/pull-universal?device_id=${encodeURIComponent(id)}`
          );
          return { config: { ...DEFAULT_DEVICE_CONFIG, ...data.config }, source: data.source };
        }
        if (bleRead && token) {
          const cfg = normalizePulledConfig(await ble.readConfig(token), base);
          saveCachedConfig(id, cfg);
          return { config: cfg, source: "ble" };
        }
        return { config: base, source: "cache" };
      },
      push: async (partial, extra) => {
        let transport: string;
        if (usb) {
          await serial.writeConfig(buildPushPayload(partial, token, extra));
          transport = "usb";
        } else if (viaServer) {
          const res = await postJson<{ transport: string }>("/api/config/push-universal", {
            device_id: id,
            transport: isEmu ? "emulator" : "auto",
            ...(Object.keys(partial).length ? { config: partial } : {}),
            ...(extra?.matty_test !== undefined ? { matty_test: extra.matty_test } : {}),
            save_as_flash_default: !isEmu,
          });
          transport = res.transport;
        } else if (bleUp) {
          if (!token) throw new Error("Pair the stick first.");
          await ble.sendJson(buildPushPayload(partial, token, extra));
          transport = "ble";
        } else {
          throw new Error("The stick is not connected.");
        }
        if (!isEmu && Object.keys(partial).length) {
          saveCachedConfig(id, { ...loadCachedConfig(id), ...partial });
          // Local development bakes the device settings into local builds as defaults
          if (local && transport !== "wifi") await postJson("/api/config/device", partial).catch(() => {});
        }
        return { transport };
      },
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selectedDevice?.id, selectedDevice?.online, selectedDevice?.ip, bleState.status, bleState.name, bleState.canReadConfig, serialState.status, serialState.deviceId, tokens, Boolean(local)]);

  // --- Firmware ---

  const targetRelease = () => {
    if (!latestRelease) throw new Error(releasesError || `No ${channel} MatOS release is available yet.`);
    return latestRelease;
  };

  const ensureUsbPort = async () => {
    if (!serial.hasPort) await serial.choose();
  };

  const loadFlashImage = async (): Promise<{ image: Uint8Array; version: string }> => {
    if (IS_WEB) {
      const rel = targetRelease();
      appendFlashLog(`Downloading MatOS v${rel.version}…`);
      return { image: await downloadAsset(rel.full), version: rel.version };
    }
    appendFlashLog("Preparing the MatOS image on the local server (build or download)…");
    const prep = await postJson<{ version: string; url: string }>("/api/matos/flash-image", {});
    const r = await fetch(prep.url);
    if (!r.ok) throw new Error(`Could not load ${prep.url} (${r.status}).`);
    return { image: new Uint8Array(await r.arrayBuffer()), version: prep.version };
  };

  /** After a fresh install: give the stick this Companion's pairing token (and, locally, the Studio's settings). */
  const provisionOverUsb = async (): Promise<string | null> => {
    // A stick put into download mode by hand often stays there until its power button is pressed: wait up to a minute
    for (let i = 0; i < 120 && serial.current.status !== "open"; i++) await sleep(500);
    let cfg: Record<string, unknown> | null = null;
    for (let i = 0; i < 7 && !cfg; i++) {
      try {
        cfg = await serial.readConfig();
      } catch {
        await sleep(1200);
      }
    }
    const id = typeof cfg?.device_id === "string" ? cfg.device_id : null;
    if (!id) return null;
    const token = getToken(id) || newToken();
    const s = studioInfo();
    const base = localRef.current
      ? await api<DeviceConfig>("/api/config/device").catch(() => null)
      : null;
    await serial.writeConfig({
      ...(base ? buildPushPayload(base) : {}),
      pair_token: token,
      studio_name: s.studio_name,
      ...(s.host ? { companion_host: s.host, companion_port: s.port, companion_audio_port: s.audio_port } : {}),
    });
    await rememberToken(id, id, token);
    return id;
  };

  const flashUsb = async (opts: { resetSettings: boolean; provision: boolean }): Promise<FlashResult> => {
    await ensureUsbPort();
    setFlashLogs([]);
    setFlashProgress(0);
    try {
      const { image, version } = await loadFlashImage();
      appendFlashLog(`Flashing MatOS v${version} (${(image.length / 1024).toFixed(0)} KB) over USB-C…`);
      await serial.flash({
        image,
        offset: 0,
        preserveSettings: !opts.resetSettings,
        onLog: appendFlashLog,
        onProgress: setFlashProgress,
      });
      let deviceId: string | null = null;
      if (opts.provision && !opts.resetSettings) {
        appendFlashLog("Waiting for the stick to start, then pairing it over USB-C…");
        deviceId = await provisionOverUsb();
        appendFlashLog(deviceId ? `${deviceId} is paired and ready.` : "Could not pair automatically; pair it below.");
        if (deviceId) selectDevice(deviceId);
      }
      return { ok: true, provisioned: Boolean(deviceId), deviceId, preservedSettings: !opts.resetSettings };
    } finally {
      setFlashProgress(null);
    }
  };

  // Software Update on the stick asks "its Studio" over Bluetooth; the web app answers from the GitHub release list.
  // The channel comes from the stick's own setting; the image for a following BLE_READY uses the same release.
  const stickReleaseRef = useRef<FirmwareRelease | null>(null);
  const releasesRef = useRef(releases);
  releasesRef.current = releases;
  useEffect(() => {
    if (!IS_WEB) return;
    ble.onStudioRequest = async (path) => {
      const u = new URL(path, "http://stick");
      if (u.pathname !== "/api/ota/check") return null;
      const ch = isRemoteChannel(u.searchParams.get("channel")) ? (u.searchParams.get("channel") as RemoteChannel) : "stable";
      const cur = u.searchParams.get("v") || "0.0.0";
      let list = releasesRef.current;
      if (!list.length) {
        try {
          list = await loadReleases();
          setReleases(list);
        } catch {
          return { status: 503, body: "Could not load the firmware list" };
        }
      }
      const rel = latestFor(list, ch);
      stickReleaseRef.current = rel;
      const change = Boolean(rel && needsChange(rel.version, cur, ch));
      appendOtaLog(
        rel
          ? `The stick checked for updates (${ch}): running v${cur}, latest v${rel.version}${change ? " - update available" : ""}.`
          : `The stick checked for updates (${ch}): no ${ch} release yet.`
      );
      return {
        status: 200,
        body: JSON.stringify({
          current_version: cur,
          latest_version: rel?.version ?? "",
          version_changed: change,
          config_changed: false,
          update_available: change,
          summary: !rel ? `No ${ch} release` : change ? `New v${rel.version}` : "Up to date",
          ...(rel ? { ota_url: rel.ota.url } : {}),
        }),
      };
    };
    return () => {
      ble.onStudioRequest = null;
    };
  }, [appendOtaLog]);

  // An update started on the stick itself asks for the image over Bluetooth: serve it like a Companion-started one
  const stickUpdateRef = useRef<() => Promise<{ token: string; loadBinary: () => Promise<Uint8Array>; log: (l: string) => void } | null>>(
    async () => null
  );
  stickUpdateRef.current = async () => {
    const name = ble.current.name;
    const token = name ? tokens[name] : null;
    if (!name || !token) {
      appendOtaLog("The stick asked for an update over Bluetooth, but it is not paired with this Companion.");
      return null;
    }
    const l = localRef.current;
    if (l) {
      appendOtaLog("Preparing the update on the local server (build or download)…");
      const prep = await postJson<{ version: string; bin_url: string }>("/api/matos/ota-binary", {});
      appendOtaLog(`Updating ${name} to v${prep.version}.`);
      return {
        token,
        log: appendOtaLog,
        loadBinary: async () => {
          const r = await fetch(prep.bin_url);
          if (!r.ok) throw new Error(`Could not load ${prep.bin_url} (${r.status}).`);
          return new Uint8Array(await r.arrayBuffer());
        },
      };
    }
    try {
      const rel = stickReleaseRef.current ?? targetRelease();
      appendOtaLog(`Updating ${name} to v${rel.version}.`);
      return { token, log: appendOtaLog, loadBinary: () => downloadAsset(rel.ota) };
    } catch (e) {
      appendOtaLog(e instanceof Error ? e.message : String(e));
      return null;
    }
  };
  useEffect(() => {
    ble.onStickUpdate = () => stickUpdateRef.current();
    return () => {
      ble.onStickUpdate = null;
    };
  }, []);

  const updateDevice = async (deviceId: string): Promise<UpdateResult> => {
    const dev = devices.find((d) => d.id === deviceId);
    if (!dev) throw new Error("Stick not found.");
    const l = localRef.current;

    if (isUsbFor(deviceId)) {
      await flashUsb({ resetSettings: false, provision: false });
      return { transport: "usb", version: serial.current.version || "" };
    }

    if (isBleFor(deviceId)) {
      const token = tokens[deviceId];
      if (!token) throw new Error("Pair the stick first.");
      let otaUrl: string;
      let version: string;
      let loadBinary: () => Promise<Uint8Array>;
      if (l) {
        appendOtaLog("Preparing the update on the local server (build or download)…");
        const prep = await postJson<{ version: string; ota_url: string; bin_url: string }>("/api/matos/ota-binary", {});
        otaUrl = prep.ota_url;
        version = prep.version;
        loadBinary = async () => {
          const r = await fetch(prep.bin_url);
          if (!r.ok) throw new Error(`Could not load ${prep.bin_url} (${r.status}).`);
          return new Uint8Array(await r.arrayBuffer());
        };
      } else {
        const rel = targetRelease();
        otaUrl = rel.ota.url;
        version = rel.version;
        loadBinary = () => downloadAsset(rel.ota);
      }
      appendOtaLog(`Updating ${deviceId} to v${version}.`);
      const transport = await ble.runOta({ pairToken: token, otaUrl, loadBinary, onLog: appendOtaLog });
      return { transport, version };
    }

    if (l && hasWifi(dev)) {
      const res = await postJson<{ transport: string; version: string }>(
        `/api/devices/${encodeURIComponent(deviceId)}/ota`,
        {}
      );
      appendOtaLog(`Update v${res.version} started over Wi-Fi; progress is shown on the stick.`);
      return res;
    }
    throw new Error("Connect the stick over Bluetooth or USB-C to update it.");
  };

  const checkForUpdates = async () => {
    if (IS_WEB) await loadWebReleases();
    else await localRef.current?.checkRelease();
  };

  const setChannel = async (ch: ReleaseChannel) => {
    if (!IS_WEB) {
      await localRef.current?.setReleaseChannel(ch);
      return;
    }
    if (ch === "local") return;
    setChannelState(ch);
    localStorage.setItem(CHANNEL_KEY, ch);
  };

  // --- Push-to-Talk ---

  const onPtt = useCallback((pressed: boolean) => {
    if (localRef.current) void postJson("/api/companion/wispr/key", { pressed }).catch(() => {});
  }, []);
  const blePtt = useBlePtt(monitorEnabled, onPtt);
  const ptt = mergePtt(blePtt, local?.audio ?? null);

  const toggleMonitor = () =>
    setMonitorEnabled((m) => {
      localStorage.setItem(MONITOR_KEY, m ? "0" : "1");
      return !m;
    });

  return {
    isWeb: IS_WEB,
    devices: hardware,
    selectedDevice,
    selectDevice,
    scanning: local?.scanning ?? false,
    scan: async () => {
      await localRef.current?.scan();
    },
    bleState,
    serialState,
    connectBluetooth,
    disconnectBluetooth: () => ble.disconnect(),
    connectUsb,
    disconnectUsb: () => serial.forget(),
    wifiReachable,
    isWifiFor,
    connectWifi: (id: string) => setWifiLink(id, true),
    disconnectWifi: (id: string) => setWifiLink(id, false),
    pairing: local?.pairing ?? null,
    pairWithPin,
    pairOverUsb,
    rejectPair,
    forget,
    configTransport,
    matos,
    releases,
    releasesError,
    latestRelease,
    checkForUpdates,
    setChannel,
    buildingMatos: local?.buildingMatos ?? false,
    updateDevice,
    flashUsb,
    flashProgress,
    flashLogs,
    otaLogs,
    appendOtaLog,
    appendBuildLog,
    clearOtaLogs: () => setOtaLogs([]),
    ptt,
    monitorEnabled,
    toggleMonitor,
    isBleFor,
    isUsbFor,
  };
}

export type CompanionController = ReturnType<typeof useCompanion>;
