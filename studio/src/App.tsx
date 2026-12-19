import React, { useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  ArrowLeft,
  Box,
  Cpu,
  Hammer,
  Link2,
  Play,
  RotateCcw,
  RotateCw,
  Square,
  Volume2,
  VolumeX,
  ZoomIn,
  ZoomOut,
} from "lucide-react";
import { LocalServer, useCompanion } from "./companion/useCompanion";
import { CompanionView } from "./components/CompanionView";
import { HardwarePanel } from "./components/HardwarePanel";
import { HomeView } from "./components/HomeView";
import { M5StickS3Mockup } from "./components/M5StickS3Mockup";
import { M5StickS3ThreeView } from "./components/M5StickS3ThreeView";
import { SerialMonitor } from "./components/SerialMonitor";
import { VersionSwitcher } from "./components/VersionSwitcher";
import { ThemeToggle } from "./theme";
import {
  CompanionAudioStatus,
  DiscoveredDevice,
  DownloadProgress,
  EmulatorStatus,
  HardwareState,
  IrEvent,
  LocalFirmware,
  MatosStatus,
  PairingState,
  ReleaseChannel,
  SerialEntry,
  UnifiedFirmware,
} from "./types";

type WorkspaceTab = "develop" | "companion";

function parseStudioRoute(loc: Location = window.location): {
  projectId: string | null;
  tab: WorkspaceTab;
  version: string | null;
  deviceId: string | null;
} {
  const m = loc.pathname.match(/^\/projects\/([^/]+)(?:\/(develop|deploy|connect|companion))?\/?$/i);
  const qs = new URLSearchParams(loc.search);
  const version = qs.get("version") || null;
  const deviceId = qs.get("device") || null;
  if (!m) {
    return { projectId: null, tab: "develop", version: null, deviceId };
  }
  const tabRaw = (m[2] || "develop").toLowerCase();
  const tab: WorkspaceTab =
    tabRaw === "companion" || tabRaw === "connect" || tabRaw === "deploy" ? "companion" : "develop";
  return {
    projectId: decodeURIComponent(m[1]),
    tab,
    version,
    deviceId,
  };
}

function buildStudioUrl(
  projectId: string | null,
  tab: WorkspaceTab,
  version: string | null,
  deviceId: string | null
): string {
  if (!projectId) return "/";
  const qs = new URLSearchParams();
  if (version) qs.set("version", version);
  if (deviceId) qs.set("device", deviceId);
  const q = qs.toString();
  return `/projects/${encodeURIComponent(projectId)}/${tab}${q ? `?${q}` : ""}`;
}

export default function App() {
  const initialRoute = useRef(parseStudioRoute()).current;
  const [projects, setProjects] = useState<UnifiedFirmware[]>([]);
  const [selectedProjectId, setSelectedProjectId] = useState<string | null>(initialRoute.projectId);
  const [selectedVersionName, setSelectedVersionName] = useState<string | null>(initialRoute.version);
  const [activeTab, setActiveTab] = useState<WorkspaceTab>(initialRoute.tab);
  const [devices, setDevices] = useState<DiscoveredDevice[]>([]);
  const [pairing, setPairing] = useState<PairingState | null>(null);
  const [scanningDevices, setScanningDevices] = useState(false);
  const [status, setStatus] = useState<EmulatorStatus | null>(null);
  const [hardware, setHardware] = useState<HardwareState | null>(null);
  const [companionAudio, setCompanionAudio] = useState<CompanionAudioStatus | null>(null);
  const [matosStatus, setMatosStatus] = useState<MatosStatus | null>(null);
  const [buildingMatos, setBuildingMatos] = useState(false);
  const [buildLog, setBuildLog] = useState("");
  const isPopStateRef = useRef(false);

  const refreshAll = useCallback(async () => {
    const [rFw, rMatos, rComp, rDevs, rPair] = await Promise.all([
      fetch("/api/firmwares"),
      fetch("/api/matos/status"),
      fetch("/api/companion/status"),
      fetch("/api/devices"),
      fetch("/api/pair/state"),
    ]);
    if (rFw.ok) {
      const data = await rFw.json();
      setProjects(data.unified || []);
    }
    if (rMatos.ok) setMatosStatus(await rMatos.json());
    if (rComp.ok) setCompanionAudio(await rComp.json());
    if (rDevs.ok) {
      const d = await rDevs.json();
      setDevices(d.devices || []);
    }
    if (rPair.ok) {
      setPairing(await rPair.json());
    }
  }, []);

  const handleScanDevices = useCallback(async () => {
    setScanningDevices(true);
    try {
      const r = await fetch("/api/devices/scan", { method: "POST" });
      if (r.ok) {
        const d = await r.json();
        setDevices(d.devices || []);
      }
      await refreshAll();
    } finally {
      setScanningDevices(false);
    }
  }, [refreshAll]);

  const handleCheckMatosRelease = useCallback(async () => {
    const r = await fetch("/api/matos/check-release", { method: "POST" });
    if (r.ok) {
      setMatosStatus(await r.json());
    }
  }, []);

  const handleSetReleaseChannel = useCallback(async (channel: ReleaseChannel) => {
    const r = await fetch("/api/matos/release-channel", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ channel }),
    });
    if (r.ok) {
      setMatosStatus(await r.json());
    }
  }, []);

  const handleBuildMatosRef = useRef<(openAfter?: boolean) => Promise<void>>(async () => {});

  // Local development: the Python server adds Wi-Fi sticks, the emulator, local builds and the Wispr hotkey
  const local: LocalServer = useMemo(
    () => ({
      devices,
      pairing,
      matos: matosStatus,
      audio: companionAudio,
      buildingMatos,
      scanning: scanningDevices,
      scan: handleScanDevices,
      refresh: refreshAll,
      buildMatos: () => handleBuildMatosRef.current(false),
      checkRelease: handleCheckMatosRelease,
      setReleaseChannel: handleSetReleaseChannel,
    }),
    [devices, pairing, matosStatus, companionAudio, buildingMatos, scanningDevices, handleScanDevices, refreshAll, handleCheckMatosRelease, handleSetReleaseChannel]
  );
  const companion = useCompanion(local);
  const companionRef = useRef(companion);
  companionRef.current = companion;
  const selectedDeviceId = companion.selectedDevice?.id ?? "";

  useEffect(() => {
    if (initialRoute.deviceId && initialRoute.deviceId !== "emulator") companionRef.current.selectDevice(initialRoute.deviceId);
  }, [initialRoute.deviceId]);

  // Sync URL bar with current route (project / tab / version / device) across page reloads & navigation
  useEffect(() => {
    const targetUrl = buildStudioUrl(
      selectedProjectId,
      activeTab,
      selectedVersionName,
      selectedDeviceId
    );
    const currentUrl = window.location.pathname + window.location.search;
    if (isPopStateRef.current) {
      isPopStateRef.current = false;
      return;
    }
    if (currentUrl !== targetUrl) {
      const samePath = window.location.pathname === targetUrl.split("?")[0];
      if (samePath) {
        window.history.replaceState(null, "", targetUrl);
      } else {
        window.history.pushState(null, "", targetUrl);
      }
    }
  }, [selectedProjectId, activeTab, selectedVersionName, selectedDeviceId]);

  // Handle browser Back / Forward buttons
  useEffect(() => {
    const onPopState = () => {
      const r = parseStudioRoute(window.location);
      isPopStateRef.current = true;
      setSelectedProjectId(r.projectId);
      setActiveTab(r.tab);
      setSelectedVersionName(r.version);
      if (r.deviceId) companionRef.current.selectDevice(r.deviceId);
    };
    window.addEventListener("popstate", onPopState);
    return () => window.removeEventListener("popstate", onPopState);
  }, []);

  const [serialLogs, setSerialLogs] = useState<SerialEntry[]>([]);
  const [irLog, setIrLog] = useState<IrEvent[]>([]);
  const [irPulse, setIrPulse] = useState(false);
  const [downloads, setDownloads] = useState<Record<string, DownloadProgress>>({});
  const [rebuildPromptKey, setRebuildPromptKey] = useState<string | null>(null);
  const [rebuildPromptDismissed, setRebuildPromptDismissed] = useState<string | null>(null);

  const [viewMode, setViewMode] = useState<"flat" | "3d">("flat");
  const [rotation, setRotation] = useState<number>(0);
  const [scale, setScale] = useState<number>(1.35);
  const userZoomedRef = useRef<boolean>(false);
  const [backlight, setBacklight] = useState<boolean>(true);
  const [audioMuted, setAudioMuted] = useState<boolean>(false);
  const [wifiSsid, setWifiSsid] = useState("MatOS-Lab");
  const [wifiPassword, setWifiPassword] = useState("matospassword");
  const [wsConnected, setWsConnected] = useState(false);

  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const stageRef = useRef<HTMLDivElement | null>(null);
  const wsRef = useRef<WebSocket | null>(null);
  const audioCtxRef = useRef<AudioContext | null>(null);
  const audioNextTimeRef = useRef<number>(0);
  const audioMutedRef = useRef<boolean>(false);

  useEffect(() => {
    audioMutedRef.current = audioMuted;
  }, [audioMuted]);

  const selectedProject = projects.find((p) => p.id === selectedProjectId) ?? null;
  const activeVersion: LocalFirmware | null =
    selectedProject?.versions.find((v) => v.filename === selectedVersionName) ??
    selectedProject?.versions[0] ??
    null;

  const triggerIrPulse = useCallback(() => {
    setIrPulse(true);
    window.setTimeout(() => setIrPulse(false), 260);
  }, []);

  const playRawPcm16 = useCallback((pcm: Int16Array, rate: number, channels: number) => {
    const frames = Math.floor(pcm.length / channels);
    if (frames <= 0 || rate < 4000) return;
    if (!audioCtxRef.current) {
      audioCtxRef.current = new AudioContext();
    }
    const ctx = audioCtxRef.current;
    if (ctx.state === "suspended") ctx.resume().catch(() => {});
    const ab = ctx.createBuffer(channels, frames, rate);
    for (let ch = 0; ch < channels; ch++) {
      const data = ab.getChannelData(ch);
      for (let i = 0; i < frames; i++) {
        data[i] = pcm[i * channels + ch] / 32768;
      }
    }
    const src = ctx.createBufferSource();
    src.buffer = ab;
    src.connect(ctx.destination);
    const now = ctx.currentTime;
    const startAt = Math.max(now + 0.02, audioNextTimeRef.current);
    src.start(startAt);
    audioNextTimeRef.current = startAt + ab.duration;
  }, []);

  useEffect(() => {
    refreshAll();
    let closed = false;
    let retryTimer: number | null = null;

    const connect = () => {
      const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
      const ws = new WebSocket(`${proto}//${window.location.host}/ws`);
      ws.binaryType = "arraybuffer";
      wsRef.current = ws;

      ws.onopen = () => setWsConnected(true);
      ws.onclose = () => {
        setWsConnected(false);
        if (!closed) retryTimer = window.setTimeout(connect, 1200);
      };

      ws.onmessage = (ev) => {
        if (ev.data instanceof ArrayBuffer) {
          const bytes = new Uint8Array(ev.data);
          if (bytes.length < 5) return;
          const kind = bytes[0];
          if (kind === 0x46 && bytes.length >= 6) {
            const view = new DataView(ev.data);
            const w = view.getUint16(1, true);
            const h = view.getUint16(3, true);
            const bl = view.getUint8(5) === 1;
            setBacklight(bl);
            const canvas = canvasRef.current;
            if (canvas && bytes.length >= 6 + w * h * 4) {
              const ctx = canvas.getContext("2d");
              if (ctx) {
                const rgba = new Uint8ClampedArray(ev.data, 6, w * h * 4);
                ctx.putImageData(new ImageData(rgba, w, h), 0, 0);
              }
            }
          } else if (kind === 0x41 && bytes.length > 9 && !audioMutedRef.current) {
            const view = new DataView(ev.data);
            const rate = view.getUint32(1, true);
            const channels = Math.max(1, view.getUint16(5, true));
            const bits = view.getUint16(7, true);
            if (bits === 16) playRawPcm16(new Int16Array(ev.data, 9), rate, channels);
          } else if (kind === 0x4d && bytes.length > 5 && companionRef.current.monitorEnabled) {
            const view = new DataView(ev.data);
            const rate = view.getUint32(1, true);
            playRawPcm16(new Int16Array(ev.data.slice(5)), rate, 1);
          }
          return;
        }

        try {
          const msg = JSON.parse(ev.data);
          switch (msg.type) {
            case "state":
              setStatus(msg.data);
              if (msg.data?.hardware) setHardware(msg.data.hardware);
              if (msg.data?.wifi) {
                setWifiSsid(msg.data.wifi.ssid);
                setWifiPassword(msg.data.wifi.password);
              }
              break;
            case "hardware":
              setHardware(msg.data);
              break;
            case "companion_status":
              setCompanionAudio(msg.data);
              break;
            case "devices_updated":
              setDevices(msg.data || []);
              break;
            case "pairing_updated":
              setPairing(msg.data || null);
              break;
            case "serial":
              setSerialLogs((prev) => [...prev.slice(-450), msg.data]);
              if (msg.data?.stream === "system" && /ota/i.test(String(msg.data?.line || ""))) {
                companionRef.current.appendOtaLog(String(msg.data.line));
              }
              break;
            case "serial_history":
              setSerialLogs(msg.data || []);
              break;
            case "ir_tx":
              triggerIrPulse();
              setIrLog((prev) => [
                ...prev.slice(-30),
                { dir: "tx", ts: Date.now(), detail: `${msg.data.edges} edges (${msg.data.total_us} µs)` },
              ]);
              break;
            case "ir_rx":
              triggerIrPulse();
              setIrLog((prev) => [
                ...prev.slice(-30),
                { dir: "rx", ts: Date.now(), detail: `${msg.data.protocol} addr=${msg.data.address} cmd=${msg.data.command}` },
              ]);
              break;
            case "download_progress":
              setDownloads((prev) => ({ ...prev, [msg.data.catalog_id]: msg.data }));
              break;
            case "firmwares_updated":
              refreshAll();
              break;
            case "matos_updated":
              setMatosStatus(msg.data);
              break;
            case "build_log":
              setBuildLog(msg.data.line);
              companionRef.current.appendBuildLog(msg.data.line);
              setSerialLogs((prev) => [
                ...prev.slice(-450),
                { ts: Date.now() / 1000, stream: "system", line: msg.data.line },
              ]);
              break;
          }
        } catch {
          // ignore
        }
      };
    };

    connect();
    return () => {
      closed = true;
      if (retryTimer) window.clearTimeout(retryTimer);
      wsRef.current?.close();
    };
  }, [refreshAll, playRawPcm16, triggerIrPulse]);

  const wsSend = useCallback((payload: object) => {
    if (wsRef.current?.readyState === WebSocket.OPEN) {
      wsRef.current.send(JSON.stringify(payload));
    }
  }, []);

  const pwrHoldTimerRef = useRef<number | null>(null);
  const poweredOnRef = useRef<boolean>(true);

  useEffect(() => {
    poweredOnRef.current = status?.powered_on ?? true;
  }, [status?.powered_on]);

  const handleReset = useCallback(() => wsSend({ type: "reset" }), [wsSend]);
  const handlePowerSwitch = useCallback(
    (on: boolean) => wsSend({ type: "power_switch", on }),
    [wsSend]
  );

  const handleButton = useCallback(
    (button: "a" | "b" | "pwr", pressed: boolean) => {
      if (button === "pwr") {
        if (pwrHoldTimerRef.current) {
          window.clearTimeout(pwrHoldTimerRef.current);
          pwrHoldTimerRef.current = null;
        }
        if (pressed) {
          if (!poweredOnRef.current) {
            // Stick is OFF -> pressing PWR turns it back ON immediately
            handlePowerSwitch(true);
            return;
          }
          // Stick is ON -> holding PWR for 1s powers it OFF (like real M5StickS3)
          pwrHoldTimerRef.current = window.setTimeout(() => {
            pwrHoldTimerRef.current = null;
            handlePowerSwitch(false);
          }, 1000);
        }
      }
      wsSend({ type: "button", button, pressed });
    },
    [wsSend, handlePowerSwitch]
  );

  const handleImuChange = useCallback(
    (patch: { pitch?: number; roll?: number; yaw?: number; shake?: boolean; slide_cm?: number; temp_c?: number }) =>
      wsSend({ type: "imu", ...patch }),
    [wsSend]
  );

  const handlePowerChange = useCallback(
    (patch: { battery_mv?: number; usb_connected?: boolean }) => wsSend({ type: "power", ...patch }),
    [wsSend]
  );

  const handleSendIrNec = useCallback(
    (address: number, command: number, _label: string) =>
      wsSend({ type: "ir_nec", address, command }),
    [wsSend]
  );

  const handleConnectivityChange = useCallback(
    (patch: { wifi_enabled?: boolean; ble_enabled?: boolean }) =>
      wsSend({ type: "connectivity", ...patch }),
    [wsSend]
  );

  const handleRotateFlat = useCallback(
    (delta: 90 | -90) => {
      setRotation((r) => {
        // Keep cumulative rotation angle so CSS rotate() always animates shortest 90° path (never 270° backwards!)
        const next = r + delta;
        const norm = ((next % 360) + 360) % 360;
        if (status?.running) {
          const roll = norm === 90 ? 90 : norm === 270 ? -90 : 0;
          const pitch = norm === 180 ? 180 : 0;
          handleImuChange({ pitch, roll, yaw: 0 });
        }
        return next;
      });
    },
    [status?.running, handleImuChange]
  );

  // Auto-fit M5StickS3 inside the Flat stage on open/resize until user manually zooms
  useEffect(() => {
    const el = stageRef.current;
    if (!el || activeTab !== "develop" || !selectedProject || viewMode !== "flat") return;

    const fit = () => {
      if (userZoomedRef.current) return;
      const availW = Math.max(200, el.clientWidth - 48);
      const availH = Math.max(200, el.clientHeight - 40);
      const normRot = ((rotation % 360) + 360) % 360;
      const isLandscape = normRot === 90 || normRot === 270;
      // bodyW = 135*s + 38, bodyH = 240*s + 104
      const maxSByH = isLandscape ? (availH - 62) / 135 : (availH - 128) / 240;
      const maxSByW = isLandscape ? (availW - 128) / 240 : (availW - 62) / 135;
      const fitted = Math.max(0.85, Math.min(1.8, Math.min(maxSByH, maxSByW)));
      setScale(Number(fitted.toFixed(2)));
    };

    fit();
    const ro = new ResizeObserver(fit);
    ro.observe(el);
    return () => ro.disconnect();
  }, [activeTab, selectedProject, viewMode, rotation]);

  // Trackpad & touch pinch-to-zoom on the emulator canvas stage
  useEffect(() => {
    const el = stageRef.current;
    if (!el || activeTab !== "develop" || !selectedProject) return;

    const onWheel = (e: WheelEvent) => {
      if (e.ctrlKey) {
        e.preventDefault();
        userZoomedRef.current = true;
        const delta = -e.deltaY * 0.01;
        setScale((s) => Math.max(0.8, Math.min(3.5, Number((s + delta).toFixed(2)))));
      }
    };

    let lastPinchDist = 0;
    const dist = (t: TouchList) =>
      Math.hypot(t[0].clientX - t[1].clientX, t[0].clientY - t[1].clientY);

    const onTouchStart = (e: TouchEvent) => {
      if (e.touches.length === 2) {
        lastPinchDist = dist(e.touches);
      }
    };
    const onTouchMove = (e: TouchEvent) => {
      if (e.touches.length === 2 && lastPinchDist > 0) {
        e.preventDefault();
        userZoomedRef.current = true;
        const d = dist(e.touches);
        const ratio = d / lastPinchDist;
        lastPinchDist = d;
        setScale((s) => Math.max(0.8, Math.min(3.5, Number((s * ratio).toFixed(2)))));
      }
    };

    el.addEventListener("wheel", onWheel, { passive: false });
    el.addEventListener("touchstart", onTouchStart, { passive: true });
    el.addEventListener("touchmove", onTouchMove, { passive: false });
    return () => {
      el.removeEventListener("wheel", onWheel);
      el.removeEventListener("touchstart", onTouchStart);
      el.removeEventListener("touchmove", onTouchMove);
    };
  }, [activeTab, selectedProject]);

  useEffect(() => {
    if (!selectedProject || activeTab !== "develop") return;
    const isTextInput = (target: EventTarget | null) => {
      const el = target as HTMLElement | null;
      if (!el) return false;
      const tag = el.tagName;
      if (tag === "TEXTAREA" || el.isContentEditable) return true;
      if (tag === "INPUT") {
        const type = (el as HTMLInputElement).type;
        return type !== "range" && type !== "checkbox" && type !== "button";
      }
      return false;
    };

    const onKeyDown = (e: KeyboardEvent) => {
      if (isTextInput(e.target) || e.metaKey || e.ctrlKey || e.altKey) return;
      const key = e.key.toLowerCase();
      if (key === "q" && !e.repeat) {
        e.preventDefault();
        handleRotateFlat(-90);
        return;
      }
      if (key === "e" && !e.repeat) {
        e.preventDefault();
        handleRotateFlat(90);
        return;
      }
      if (!status?.running) return;

      if (e.code === "Space" || e.key === "Enter" || e.key === "ArrowDown") {
        e.preventDefault();
        e.stopPropagation();
        if (!e.repeat) handleButton("a", true);
      } else if (key === "b" || e.key === "ArrowRight" || e.key === "ArrowUp") {
        e.preventDefault();
        e.stopPropagation();
        if (!e.repeat) handleButton("b", true);
      } else if (key === "p") {
        e.preventDefault();
        e.stopPropagation();
        if (!e.repeat) handleButton("pwr", true);
      } else if (key === "r" && !e.repeat) {
        e.preventDefault();
        handleReset();
      } else if (key === "x" && !e.repeat) {
        e.preventDefault();
        handleImuChange({ shake: true });
      } else if (key === "w") {
        e.preventDefault();
        handleImuChange({ pitch: Math.min(180, (hardware?.imu.pitch ?? 0) + 15) });
      } else if (key === "s") {
        e.preventDefault();
        handleImuChange({ pitch: Math.max(-180, (hardware?.imu.pitch ?? 0) - 15) });
      } else if (key === "a") {
        e.preventDefault();
        handleImuChange({ roll: Math.max(-180, (hardware?.imu.roll ?? 0) - 15) });
      } else if (key === "d") {
        e.preventDefault();
        handleImuChange({ roll: Math.min(180, (hardware?.imu.roll ?? 0) + 15) });
      }
    };

    const onKeyUp = (e: KeyboardEvent) => {
      if (isTextInput(e.target) || !status?.running) return;
      const key = e.key.toLowerCase();
      if (e.code === "Space" || e.key === "Enter" || e.key === "ArrowDown") {
        e.preventDefault();
        handleButton("a", false);
      } else if (key === "b" || e.key === "ArrowRight" || e.key === "ArrowUp") {
        e.preventDefault();
        handleButton("b", false);
      } else if (key === "p") {
        e.preventDefault();
        handleButton("pwr", false);
      }
    };

    const onBlur = () => {
      if (!status?.running) return;
      handleButton("a", false);
      handleButton("b", false);
      handleButton("pwr", false);
    };

    // Capture phase ensures focused buttons/selects never hijack Arrow/Space shortcuts
    window.addEventListener("keydown", onKeyDown, true);
    window.addEventListener("keyup", onKeyUp, true);
    window.addEventListener("blur", onBlur);
    return () => {
      window.removeEventListener("keydown", onKeyDown, true);
      window.removeEventListener("keyup", onKeyUp, true);
      window.removeEventListener("blur", onBlur);
    };
  }, [selectedProject, activeTab, status?.running, hardware?.imu.pitch, hardware?.imu.roll, handleButton, handleImuChange, handleReset]);

  const handleBootFirmware = async (fw: LocalFirmware) => {
    setSelectedVersionName(fw.filename);
    setRotation(fw.meta?.default_rotation ?? selectedProject?.default_rotation ?? 0);
    await fetch("/api/emulator/start", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        filename: fw.filename,
        wifi_ssid: wifiSsid,
        wifi_password: wifiPassword,
      }),
    });
  };

  const handleOpenProject = (proj: UnifiedFirmware, autoBoot = false) => {
    setSelectedProjectId(proj.id);
    const firstVer = proj.versions[0] ?? null;
    setSelectedVersionName(firstVer?.filename ?? null);
    setRotation(firstVer?.meta?.default_rotation ?? proj.default_rotation ?? 0);
    setActiveTab("develop");
    if (autoBoot && firstVer) {
      if (!status?.running || status.firmware?.filename !== firstVer.filename) {
        handleBootFirmware(firstVer);
      }
    }
  };

  // Entering Develop on MatOS: check for a newer source version / changed config and offer a rebuild
  useEffect(() => {
    if (activeTab !== "develop" || selectedProjectId !== "matos") {
      setRebuildPromptKey(null);
      return;
    }
    let cancelled = false;
    fetch("/api/matos/status")
      .then((r) => (r.ok ? r.json() : null))
      .then((st: MatosStatus | null) => {
        if (cancelled || !st) return;
        setMatosStatus(st);
        if (st.build_needed && st.idf_installed) {
          setRebuildPromptKey(`${st.source_version ?? ""}|${st.change_reason ?? ""}`);
        } else {
          setRebuildPromptKey(null);
        }
      })
      .catch(() => {});
    return () => {
      cancelled = true;
    };
  }, [activeTab, selectedProjectId]);

  const handleStop = async () => {
    await fetch("/api/emulator/stop", { method: "POST" });
  };

  const handleBuildMatos = async (openAfter = true) => {
    setBuildingMatos(true);
    setBuildLog("Starting ESP-IDF build…");
    try {
      const r = await fetch("/api/matos/build", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ auto_boot: true }),
      });
      const data = await r.json();
      await refreshAll();
      if (data.ok && data.firmware) {
        setRotation(0);
        setBuildLog("Build succeeded — MatOS is running!");
        if (openAfter) {
          setSelectedProjectId("matos");
          setSelectedVersionName(data.firmware.filename);
          setActiveTab("develop");
        }
      } else {
        setBuildLog(`Build failed (exit ${data.exit_code ?? r.status})`);
      }
    } finally {
      setBuildingMatos(false);
    }
  };

  handleBuildMatosRef.current = handleBuildMatos;

  const handleDownloadCatalog = async (id: string) => {
    await fetch(`/api/firmwares/catalog/${id}/download`, { method: "POST" });
    await refreshAll();
  };

  const handleDownloadUrl = async (url: string) => {
    await fetch("/api/firmwares/download-url", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ url }),
    });
    await refreshAll();
  };

  const handleUploadFile = async (file: File) => {
    const fd = new FormData();
    fd.append("file", file);
    await fetch("/api/firmwares/upload", { method: "POST", body: fd });
    await refreshAll();
  };

  const handleDeleteFirmware = async (filename: string) => {
    await fetch(`/api/firmwares/${encodeURIComponent(filename)}`, { method: "DELETE" });
    await refreshAll();
  };

  const handleDisplayMode = async (offset_mode: "auto" | "sticks3" | "raw") => {
    const r = await fetch("/api/emulator/display", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ offset_mode }),
    });
    if (r.ok) setStatus(await r.json());
  };

  // Avoid flashing HomeView during initial route hydration on direct reload of /projects/...
  if (selectedProjectId && !selectedProject && projects.length === 0) {
    return (
      <div className="h-screen w-screen flex items-center justify-center bg-canvas text-fg-muted text-xs font-mono">
        Loading workspace...
      </div>
    );
  }

  // --- HOME SCREEN ---
  if (!selectedProject) {
    return (
      <HomeView
        projects={projects}
        matos={matosStatus}
        buildingMatos={buildingMatos}
        buildLog={buildLog}
        runningFilename={status?.running ? status.firmware?.filename ?? null : null}
        wsConnected={wsConnected}
        onOpenProject={handleOpenProject}
        onDownloadUrl={handleDownloadUrl}
        onUploadFile={handleUploadFile}
      />
    );
  }

  // --- FIRMWARE DETAIL & WORKSPACE ---
  const isThisRunning = Boolean(
    activeVersion && status?.running && status.firmware?.filename === activeVersion.filename
  );
  const isMatos = selectedProject.id === "matos";

  return (
    <div className="h-screen w-screen overflow-hidden flex flex-col bg-canvas text-fg">
      {/* Workspace Top Bar (relative z-40 keeps VersionSwitcher popover above stage & sticky bars) */}
      <header className="relative z-40 px-4 py-2.5 border-b border-border-subtle bg-chrome backdrop-blur-md flex items-center justify-between gap-3 shrink-0">
        <div className="flex items-center gap-3 min-w-0">
          <button
            type="button"
            onClick={() => setSelectedProjectId(null)}
            className="inline-flex items-center gap-1.5 px-2.5 py-1.5 rounded-xl text-xs font-medium bg-surface hover:bg-surface-2 text-fg-secondary hover:text-fg border border-border-subtle shadow-xs transition-colors cursor-pointer"
          >
            <ArrowLeft className="w-3.5 h-3.5" />
            Home
          </button>

          <div className="h-5 w-px bg-border-subtle" />

          <div className="min-w-0 flex items-center gap-2">
            <span
              className={`w-2 h-2 rounded-full shrink-0 ${
                isThisRunning
                  ? "bg-emerald-500 shadow-[0_0_8px_#10b981]"
                  : "bg-fg-faint"
              }`}
            />
            <span className="text-sm font-bold text-fg truncate">
              {selectedProject.name}
            </span>
            <VersionSwitcher
                project={selectedProject}
                activeVersion={activeVersion}
                runningFilename={status?.running ? status.firmware?.filename ?? null : null}
                matos={matosStatus}
                buildingMatos={buildingMatos}
                buildLog={buildLog}
                downloadProgress={downloads[selectedProject.id]}
                onSelectVersion={(fw) => {
                  setSelectedVersionName(fw.filename);
                  setRotation(fw.meta?.default_rotation ?? selectedProject.default_rotation ?? 0);
                }}
                onLaunchVersion={(fw) => {
                  setActiveTab("develop");
                  handleBootFirmware(fw);
                }}
                onBuildMatos={() => handleBuildMatos(true)}
                onDownloadLatest={handleDownloadCatalog}
                onDeleteVersion={handleDeleteFirmware}
              />
            {companion.ptt.ptt_active && (
              <span className="text-[10px] font-mono font-bold px-2 py-0.5 rounded-full bg-rose-500/15 text-rose-600 dark:text-rose-300 border border-rose-500/35 animate-pulse">
                ● MIC LIVE
              </span>
            )}
          </div>
        </div>

        {/* 2-Stage Workspace Navigation: Develop | Companion */}
        <nav className="flex items-center gap-1 p-1 rounded-xl bg-surface-2 border border-border-subtle">
            {[
              { id: "develop" as const, label: "Develop", icon: Cpu },
              { id: "companion" as const, label: "Companion", icon: Link2 },
            ].map((tab) => {
              const Icon = tab.icon;
              const active = activeTab === tab.id;
              return (
                <button
                  key={tab.id}
                  type="button"
                  onClick={() => setActiveTab(tab.id)}
                  className={`inline-flex items-center gap-1.5 px-3.5 py-1.5 rounded-lg text-xs font-semibold transition-all cursor-pointer ${
                    active
                      ? "bg-orange-500 text-white shadow-sm"
                      : "text-fg-muted hover:text-fg hover:bg-surface/70"
                  }`}
                >
                  <Icon className="w-3.5 h-3.5" />
                  {tab.label}
                  {tab.id === "companion" && (pairing?.pending?.length ?? 0) > 0 && (
                    <span className="ml-0.5 w-2 h-2 rounded-full bg-emerald-400 animate-ping" />
                  )}
                </button>
              );
            })}
          </nav>

        {/* Right Controls: ThemeToggle only so Develop | Companion tabs never shift! */}
        <div className="flex items-center gap-2 shrink-0">
          <ThemeToggle />
        </div>
      </header>

      {/* New-version prompt: shown over Develop when the MatOS source is newer than the last build */}
      {activeTab === "develop" && isMatos && rebuildPromptKey !== null && rebuildPromptKey !== rebuildPromptDismissed && (
        <div className="fixed inset-0 z-50 flex items-center justify-center bg-slate-950/50 dark:bg-black/65 backdrop-blur-sm p-4">
          <div className="w-full max-w-md rounded-2xl border border-orange-500/40 bg-surface p-6 space-y-4 shadow-popover">
            <div className="flex items-start gap-3">
              <div className="w-10 h-10 rounded-xl bg-orange-500/12 border border-orange-500/30 flex items-center justify-center text-orange-600 dark:text-orange-300 shrink-0">
                <Hammer className="w-5 h-5" />
              </div>
              <div className="space-y-1">
                <div className="text-sm font-bold text-fg">
                  {matosStatus?.built_version ? "New MatOS version available" : "MatOS has not been built yet"}
                </div>
                <div className="text-xs text-fg-muted">
                  {matosStatus?.built_version
                    ? `Source v${matosStatus.source_version ?? "?"} · last build v${matosStatus.built_version}`
                    : `Source v${matosStatus?.source_version ?? "?"}`}
                  {matosStatus?.change_reason ? ` · ${matosStatus.change_reason}` : ""}
                </div>
                <div className="text-xs text-fg-secondary pt-1">Rebuild now so the emulator and OTA run the latest firmware?</div>
              </div>
            </div>
            {buildingMatos && buildLog && (
              <div className="text-[11px] font-mono text-orange-700 dark:text-orange-200 bg-orange-500/10 border border-orange-500/25 rounded-xl px-3 py-2 truncate">
                {buildLog}
              </div>
            )}
            <div className="flex justify-end gap-2">
              <button
                type="button"
                disabled={buildingMatos}
                onClick={() => setRebuildPromptDismissed(rebuildPromptKey)}
                className="px-3.5 py-2 rounded-xl text-xs font-semibold bg-surface-2 hover:bg-surface-3 text-fg-secondary border border-border disabled:opacity-40 cursor-pointer"
              >
                Later
              </button>
              <button
                type="button"
                disabled={buildingMatos}
                onClick={async () => {
                  await handleBuildMatos(true);
                  setRebuildPromptDismissed(rebuildPromptKey);
                }}
                className="inline-flex items-center gap-1.5 px-3.5 py-2 rounded-xl text-xs font-bold bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400 text-white disabled:opacity-40 cursor-pointer"
              >
                <Hammer className={`w-3.5 h-3.5 ${buildingMatos ? "animate-spin" : ""}`} />
                {buildingMatos ? "Building..." : "Rebuild & Launch"}
              </button>
            </div>
          </div>
        </div>
      )}

      {/* Stage 1: Develop (Emulator) */}
      {activeTab === "develop" && (
        <div className="flex-1 min-h-0 flex overflow-hidden">
          <div className="flex-1 min-w-0 flex flex-col overflow-hidden">
            <div className="px-4 py-1.5 border-b border-border-subtle bg-surface/80 flex items-center justify-between gap-2 flex-wrap text-xs">
              <div className="flex items-center gap-2 font-mono text-[11px] text-fg-muted">
                <span>135×240 ST7789P3</span>
                {activeVersion && (
                  <>
                    <span>·</span>
                    <span>{activeVersion.size_mb} MB</span>
                    {activeVersion.elf_path && <span className="text-sky-600 dark:text-sky-400">· +ELF</span>}
                  </>
                )}

                  <div className="flex items-center gap-1.5 ml-2 font-sans">
                    {isMatos && matosStatus?.idf_installed && (
                      <button
                        type="button"
                        disabled={buildingMatos}
                        onClick={() => handleBuildMatos(true)}
                        className="inline-flex items-center gap-1 px-2.5 py-1 rounded-lg text-[11px] font-semibold bg-orange-500/10 hover:bg-orange-500/20 text-orange-600 dark:text-orange-300 border border-orange-500/30 disabled:opacity-40 transition-colors cursor-pointer"
                      >
                        <Hammer className={`w-3 h-3 ${buildingMatos ? "animate-spin" : ""}`} />
                        {buildingMatos ? "Building..." : "Rebuild"}
                      </button>
                    )}

                    {activeVersion &&
                      (isThisRunning ? (
                        <>
                          <button
                            type="button"
                            onClick={handleReset}
                            className="inline-flex items-center gap-1 px-2 py-1 rounded-lg text-[11px] font-medium bg-surface hover:bg-surface-2 text-fg-secondary hover:text-fg border border-border transition-colors cursor-pointer"
                            title="Reset (R)"
                          >
                            <RotateCcw className="w-3 h-3" />
                            Reset
                          </button>
                          <button
                            type="button"
                            onClick={handleStop}
                            className="inline-flex items-center gap-1 px-2 py-1 rounded-lg text-[11px] font-medium bg-rose-500/12 hover:bg-rose-500/20 text-rose-600 dark:text-rose-300 border border-rose-500/30 transition-colors cursor-pointer"
                          >
                            <Square className="w-2.5 h-2.5 fill-current" />
                            Stop
                          </button>
                        </>
                      ) : (
                        <button
                          type="button"
                          onClick={() => handleBootFirmware(activeVersion)}
                          className="inline-flex items-center gap-1 px-2.5 py-1 rounded-lg text-[11px] font-bold bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400 text-white shadow-xs transition-colors cursor-pointer"
                        >
                          <Play className="w-3 h-3 fill-current" />
                          Start
                        </button>
                      ))}
                  </div>
              </div>

              <div className="flex items-center gap-1.5">
                {/* Flat / 3D View Switcher */}
                <div className="inline-flex items-center rounded-lg bg-surface-2 border border-border-subtle p-0.5 mr-1">
                  <button
                    type="button"
                    onClick={() => setViewMode("flat")}
                    className={`px-2 py-0.5 rounded-md text-[11px] font-semibold transition-colors cursor-pointer ${
                      viewMode === "flat"
                        ? "bg-orange-500 text-white shadow-xs"
                        : "text-fg-muted hover:text-fg"
                    }`}
                  >
                    Flat
                  </button>
                  <button
                    type="button"
                    onClick={() => setViewMode("3d")}
                    className={`inline-flex items-center gap-1 px-2 py-0.5 rounded-md text-[11px] font-semibold transition-colors cursor-pointer ${
                      viewMode === "3d"
                        ? "bg-orange-500 text-white shadow-xs"
                        : "text-fg-muted hover:text-fg"
                    }`}
                  >
                    <Box className="w-3 h-3" />
                    3D
                  </button>
                </div>

                {viewMode === "flat" ? (
                  <div className="inline-flex items-center rounded-lg bg-surface border border-border-subtle overflow-hidden">
                    <button
                      type="button"
                      onClick={() => handleRotateFlat(-90)}
                      className="px-2 py-1 hover:bg-surface-2 text-fg-secondary hover:text-fg cursor-pointer"
                      title="Rotate 90° left (Q)"
                    >
                      <RotateCcw className="w-3 h-3" />
                    </button>
                    <span className="px-1.5 text-[11px] font-mono text-fg-secondary border-x border-border-subtle">
                      {((rotation % 360) + 360) % 360}°
                    </span>
                    <button
                      type="button"
                      onClick={() => handleRotateFlat(90)}
                      className="px-2 py-1 hover:bg-surface-2 text-fg-secondary hover:text-fg cursor-pointer"
                      title="Rotate 90° right (E)"
                    >
                      <RotateCw className="w-3 h-3" />
                    </button>
                  </div>
                ) : (
                  <button
                    type="button"
                    onClick={() => handleImuChange({ pitch: 0, roll: 0, yaw: 0 })}
                    className="inline-flex items-center gap-1 px-2 py-1 rounded-lg text-[11px] font-semibold bg-surface hover:bg-surface-2 text-fg-secondary hover:text-fg border border-border-subtle cursor-pointer"
                    title="Reset 3D view to Front (0°, 0°, 0°)"
                  >
                    <RotateCcw className="w-3 h-3" />
                    Front Reset
                  </button>
                )}
                <button
                  type="button"
                  onClick={() => {
                    userZoomedRef.current = true;
                    setScale((s) => Math.max(0.8, Number((s - 0.2).toFixed(2))));
                  }}
                  className="p-1 rounded-lg bg-surface hover:bg-surface-2 text-fg-secondary hover:text-fg border border-border-subtle cursor-pointer"
                  title="Zoom out (or trackpad pinch)"
                >
                  <ZoomOut className="w-3.5 h-3.5" />
                </button>
                <button
                  type="button"
                  onClick={() => {
                    userZoomedRef.current = false;
                    setScale(1.35);
                  }}
                  className="text-[11px] font-mono text-fg-muted hover:text-fg w-10 text-center cursor-pointer"
                  title="Click to Auto-Fit"
                >
                  {Math.round(scale * 100)}%
                </button>
                <button
                  type="button"
                  onClick={() => {
                    userZoomedRef.current = true;
                    setScale((s) => Math.min(3.5, Number((s + 0.2).toFixed(2))));
                  }}
                  className="p-1 rounded-lg bg-surface hover:bg-surface-2 text-fg-secondary hover:text-fg border border-border-subtle cursor-pointer"
                  title="Zoom in (or trackpad pinch)"
                >
                  <ZoomIn className="w-3.5 h-3.5" />
                </button>
                <button
                  type="button"
                  onClick={() => setAudioMuted((m) => !m)}
                  className={`p-1 rounded-lg border cursor-pointer ${
                    audioMuted
                      ? "bg-surface-2 text-fg-faint border-border-subtle"
                      : "bg-surface hover:bg-surface-2 text-fg-secondary hover:text-fg border-border-subtle"
                  }`}
                >
                  {audioMuted ? <VolumeX className="w-3.5 h-3.5" /> : <Volume2 className="w-3.5 h-3.5" />}
                </button>
                <select
                  value={status?.display.offset_mode ?? "auto"}
                  onChange={(e) => handleDisplayMode(e.target.value as "auto" | "sticks3" | "raw")}
                  className="px-2 py-1 rounded-lg text-[11px] font-mono bg-surface text-fg-secondary border border-border-subtle focus:outline-none cursor-pointer"
                >
                  <option value="auto">LCD: Auto</option>
                  <option value="sticks3">LCD: StickS3</option>
                  <option value="raw">LCD: Raw</option>
                </select>
              </div>
            </div>

            <div className="flex-1 min-h-0 flex overflow-hidden">
              {/* Left Shortcuts Panel (Minimal) */}
              <div className="hidden lg:flex w-44 shrink-0 border-r border-border-subtle bg-surface/65 p-3 flex-col overflow-y-auto">
                <div className="space-y-2.5">
                  <div className="text-[10px] font-semibold uppercase tracking-widest text-fg-muted">
                    Shortcuts
                  </div>

                  <div className="space-y-1.5 text-[11px]">
                    {[
                      { title: "Front", k: "↓ / Space" },
                      { title: "Side Button", k: "→ / B" },
                      { title: "Power Button", k: "P" },
                      { title: "Tilting", k: "WASD" },
                      { title: "Shake", k: "X" },
                      { title: "Zoom", k: "Pinch" },
                    ].map((s) => (
                      <div
                        key={s.title}
                        className="rounded-lg bg-surface border border-border-subtle px-2.5 py-1.5 flex items-center justify-between gap-1"
                      >
                        <span className="font-medium text-fg-secondary">{s.title}</span>
                        <kbd className="font-mono text-[10px] font-bold px-1.5 py-0.5 rounded bg-orange-500/12 text-orange-600 dark:text-orange-300 border border-orange-500/25 shrink-0">
                          {s.k}
                        </kbd>
                      </div>
                    ))}
                  </div>
                </div>
              </div>

              {/* Centered Emulator Canvas Stage (Flat or Three.js 3D) */}
              <div
                ref={stageRef}
                className="flex-1 min-w-0 min-h-0 lab-grid flex items-center justify-center p-4 overflow-auto touch-none relative"
              >
                {/* Keep Flat mockup mounted (hidden in 3D mode) so canvasRef stays continuous for Three.js CanvasTexture */}
                <div className={viewMode === "flat" ? "block" : "hidden"}>
                  <M5StickS3Mockup
                    canvasRef={canvasRef}
                    running={isThisRunning && (status?.powered_on ?? true)}
                    poweredOff={isThisRunning && !(status?.powered_on ?? true)}
                    backlight={backlight && (status?.powered_on ?? true)}
                    rotation={rotation}
                    scale={scale}
                    hardware={hardware}
                    irPulse={irPulse}
                    onButton={handleButton}
                  />
                </div>

                {viewMode === "3d" && (
                  <M5StickS3ThreeView
                    sourceCanvasRef={canvasRef}
                    running={isThisRunning && (status?.powered_on ?? true)}
                    poweredOff={isThisRunning && !(status?.powered_on ?? true)}
                    backlight={backlight && (status?.powered_on ?? true)}
                    scale={scale}
                    hardware={hardware}
                    irPulse={irPulse}
                    onButton={handleButton}
                    onImuChange={handleImuChange}
                  />
                )}
              </div>
            </div>

            <SerialMonitor
              logs={serialLogs}
              running={isThisRunning}
              onClear={() => setSerialLogs([])}
              onSend={(text) => wsSend({ type: "serial", text })}
            />
          </div>

          <HardwarePanel
            viewMode={viewMode}
            status={status}
            hardware={hardware}
            irLog={irLog}
            onWifiChange={(ssid, pass) => {
              setWifiSsid(ssid);
              setWifiPassword(pass);
            }}
            onImuChange={handleImuChange}
            onPowerChange={handlePowerChange}
            onConnectivityChange={handleConnectivityChange}
            onSendIrNec={handleSendIrNec}
          />
        </div>
      )}

      {/* Stage 2: Companion (the same view as the hosted web Companion) */}
      {activeTab === "companion" && (
        <CompanionView c={companion} />
      )}
    </div>
  );
}
