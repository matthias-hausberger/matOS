import React, { useRef, useState } from "react";
import {
  ArrowRight,
  CheckCircle2,
  Cpu,
  Download,
  HardDrive,
  Link2,
  Mic,
  Play,
  RadioTower,
  Sparkles,
  Upload,
  Wifi,
} from "lucide-react";
import { MatosStatus, UnifiedFirmware } from "../types";
import { ThemeToggle } from "../theme";

interface Props {
  projects: UnifiedFirmware[];
  matos: MatosStatus | null;
  buildingMatos: boolean;
  buildLog: string;
  runningFilename: string | null;
  wsConnected: boolean;
  onOpenProject: (project: UnifiedFirmware, autoBoot?: boolean) => void;
  onDownloadUrl: (url: string) => Promise<void>;
  onUploadFile: (file: File) => Promise<void>;
}

export const HomeView: React.FC<Props> = ({
  projects,
  matos,
  buildLog,
  runningFilename,
  wsConnected,
  onOpenProject,
  onDownloadUrl,
  onUploadFile,
}) => {
  const [urlInput, setUrlInput] = useState("");
  const [urlBusy, setUrlBusy] = useState(false);
  const [dragOver, setDragOver] = useState(false);
  const fileRef = useRef<HTMLInputElement>(null);

  const matosProject = projects.find((p) => p.id === "matos") ?? null;
  const otherProjects = projects.filter((p) => p.id !== "matos");

  const handleUrlSubmit = async (e: React.FormEvent) => {
    e.preventDefault();
    const trimmed = urlInput.trim();
    if (!trimmed) return;
    setUrlBusy(true);
    try {
      await onDownloadUrl(trimmed);
      setUrlInput("");
    } finally {
      setUrlBusy(false);
    }
  };

  const handleDrop = async (e: React.DragEvent) => {
    e.preventDefault();
    setDragOver(false);
    for (const f of Array.from(e.dataTransfer.files)) {
      if (f.name.endsWith(".bin") || f.name.endsWith(".elf")) {
        await onUploadFile(f);
      }
    }
  };

  const matosLatest = matosProject?.versions[0] ?? null;
  const matosRunning = Boolean(
    matosProject?.versions.some((v) => v.filename === runningFilename)
  );

  return (
    <div className="min-h-screen w-full bg-canvas text-fg flex flex-col">
      {/* Top Navigation Bar */}
      <header className="sticky top-0 z-20 border-b border-border-subtle bg-chrome backdrop-blur-md">
        <div className="max-w-6xl mx-auto px-6 py-4 flex items-center justify-between gap-4">
          <div className="flex items-center gap-3">
            <div className="w-10 h-10 rounded-2xl bg-gradient-to-br from-orange-500 to-amber-500 flex items-center justify-center shadow-[0_6px_20px_rgba(249,115,22,0.32)]">
              <Cpu className="w-5 h-5 text-white stroke-[2.3]" />
            </div>
            <div>
              <h1 className="text-base font-bold tracking-tight text-fg flex items-center gap-2">
                MatOS Studio
                <span className="text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full bg-orange-500/12 text-orange-600 dark:text-orange-300 border border-orange-500/25">
                  M5StickS3
                </span>
              </h1>
              <p className="text-xs text-fg-muted">
                Firmware Hub · Visual Emulator · Device Companion · USB &amp; OTA
              </p>
            </div>
          </div>

          <div className="flex items-center gap-2.5 text-xs font-mono">
            <span
              className={`inline-flex items-center gap-1.5 px-2.5 py-1 rounded-full border ${
                wsConnected
                  ? "bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border-emerald-500/25"
                  : "bg-rose-500/10 text-rose-700 dark:text-rose-300 border-rose-500/25"
              }`}
            >
              <span
                className={`w-1.5 h-1.5 rounded-full ${
                  wsConnected ? "bg-emerald-500" : "bg-rose-500"
                }`}
              />
              {wsConnected ? "Server Online" : "Offline"}
            </span>
            {matos?.idf_installed && (
              <span className="hidden sm:inline-flex items-center gap-1.5 px-2.5 py-1 rounded-full bg-surface text-fg-secondary border border-border-subtle">
                ESP-IDF v5.4
              </span>
            )}
            {matos?.ota_ready && (
              <span
                className="hidden md:inline-flex items-center gap-1.5 px-2.5 py-1 rounded-full bg-sky-500/10 text-sky-700 dark:text-sky-300 border border-sky-500/25"
                title={matos.ota_urls.lan}
              >
                <RadioTower className="w-3.5 h-3.5" />
                OTA #{matos.ota_sha}
              </span>
            )}
            <ThemeToggle />
          </div>
        </div>
      </header>

      {/* Main Dashboard Content */}
      <main className="flex-1 max-w-6xl w-full mx-auto px-6 py-8 space-y-10">
        {/* Hero Card: MatOS */}
        {matosProject && (
          <section>
            <div className="flex items-center gap-2 mb-3.5">
              <Sparkles className="w-4 h-4 text-orange-500" />
              <h2 className="text-xs font-semibold uppercase tracking-widest text-fg-muted">
                Custom Firmware OS
              </h2>
            </div>

            <div
              onClick={() => onOpenProject(matosProject, false)}
              className="group relative overflow-hidden rounded-3xl border border-orange-500/30 hover:border-orange-500/55 bg-gradient-to-br from-orange-50 via-white to-amber-50/40 dark:from-[#191418] dark:via-[#111727] dark:to-[#0c1220] p-6 sm:p-7 shadow-card transition-all cursor-pointer"
            >
              <div className="pointer-events-none absolute -right-24 -top-24 w-72 h-72 rounded-full bg-orange-500/12 blur-3xl" />

              <div className="relative flex flex-col lg:flex-row lg:items-center justify-between gap-6">
                <div className="space-y-3 max-w-2xl">
                  <div className="flex flex-wrap items-center gap-2">
                    <span className="text-2xl font-extrabold tracking-tight text-fg">
                      MatOS
                    </span>
                    <span className="text-xs font-mono font-semibold px-2.5 py-0.5 rounded-full bg-orange-500/15 text-orange-700 dark:text-orange-300 border border-orange-500/30">
                      {matosLatest?.meta?.version ? `v${matosLatest.meta.version}` : "ESP-IDF"}
                    </span>
                    {matosRunning && (
                      <span className="text-xs font-mono font-semibold px-2.5 py-0.5 rounded-full bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/30">
                        ● Running in Emulator
                      </span>
                    )}
                  </div>

                  <p className="text-sm text-fg-secondary leading-relaxed">
                    {matosProject.description}
                  </p>

                  <div className="flex flex-wrap gap-2 pt-1 text-[11px] font-mono text-fg-secondary">
                    <span className="inline-flex items-center gap-1.5 px-2.5 py-1 rounded-xl bg-surface/90 border border-border-subtle">
                      <Mic className="w-3.5 h-3.5 text-orange-500" />
                      PTT Mic (BLE + Wi-Fi)
                    </span>
                    <span className="inline-flex items-center gap-1.5 px-2.5 py-1 rounded-xl bg-surface/90 border border-border-subtle">
                      <Wifi className="w-3.5 h-3.5 text-sky-500" />
                      Companion Web-UI
                    </span>
                    <span className="inline-flex items-center gap-1.5 px-2.5 py-1 rounded-xl bg-surface/90 border border-border-subtle">
                      <RadioTower className="w-3.5 h-3.5 text-emerald-500" />
                      Local OTA
                    </span>
                    {matosLatest && (
                      <span className="inline-flex items-center gap-1.5 px-2.5 py-1 rounded-xl bg-surface/90 border border-border-subtle text-fg-muted">
                        <HardDrive className="w-3.5 h-3.5" />
                        {matosLatest.size_mb} MB · {matosProject.versions.length} Build(s)
                      </span>
                    )}
                  </div>

                  {buildLog && (
                    <div className="text-xs font-mono text-orange-700 dark:text-orange-200 bg-orange-500/10 border border-orange-500/25 rounded-xl px-3 py-2 truncate">
                      {buildLog}
                    </div>
                  )}
                </div>

                <div className="flex flex-col sm:flex-row lg:flex-col gap-2.5 shrink-0 min-w-[220px]">
                  <button
                    type="button"
                    onClick={(e) => {
                      e.stopPropagation();
                      onOpenProject(matosProject, Boolean(matosLatest));
                    }}
                    className="inline-flex items-center justify-center gap-2 px-5 py-3 rounded-xl text-sm font-bold bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400 text-white shadow-[0_8px_24px_rgba(249,115,22,0.28)] transition-all cursor-pointer"
                  >
                    <Play className="w-4 h-4 fill-current" />
                    Open
                    <ArrowRight className="w-4 h-4" />
                  </button>
                </div>
              </div>
            </div>
          </section>
        )}

        {/* Unified Firmwares Grid (Installed + Catalog merged!) */}
        <section>
          <div className="flex items-center justify-between mb-3.5">
            <h2 className="text-xs font-semibold uppercase tracking-widest text-fg-muted">
              Firmwares ({otherProjects.length})
            </h2>
            <span className="text-xs text-fg-muted">
              Select a firmware for versions, updates, emulator &amp; USB flash
            </span>
          </div>

          <div className="grid grid-cols-1 md:grid-cols-2 lg:grid-cols-3 gap-4">
            {otherProjects.map((proj) => {
              const latest = proj.versions[0] ?? null;
              const isRunning = proj.versions.some((v) => v.filename === runningFilename);
              return (
                <div
                  key={proj.id}
                  onClick={() => onOpenProject(proj, false)}
                  className={`group rounded-2xl border p-5 flex flex-col justify-between gap-4 shadow-card transition-all cursor-pointer ${
                    isRunning
                      ? "bg-orange-500/8 border-orange-500/50"
                      : "bg-surface border-border-subtle hover:border-border-strong hover:-translate-y-0.5"
                  }`}
                >
                  <div className="space-y-2.5">
                    <div className="flex items-start justify-between gap-2">
                      <h3 className="text-sm font-bold text-fg">
                        {proj.name}
                      </h3>
                      {proj.installed ? (
                        proj.update_available && proj.latest_remote_version ? (
                          <span className="inline-flex items-center gap-1 text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full bg-orange-500/12 text-orange-700 dark:text-orange-300 border border-orange-500/30 shrink-0">
                            <Download className="w-3 h-3" />
                            Update {proj.latest_remote_version}
                          </span>
                        ) : (
                          <span className="inline-flex items-center gap-1 text-[10px] font-mono font-semibold px-2 py-0.5 rounded-full bg-emerald-500/10 text-emerald-700 dark:text-emerald-300 border border-emerald-500/25 shrink-0">
                            <CheckCircle2 className="w-3 h-3" />
                            Up to date ({latest?.meta?.version || "Installed"})
                          </span>
                        )
                      ) : (
                        <span className="inline-flex items-center gap-1 text-[10px] font-mono px-2 py-0.5 rounded-full bg-surface-2 text-fg-muted border border-border-subtle shrink-0">
                          <Download className="w-3 h-3" />
                          {proj.latest_remote_version || "Available"}
                        </span>
                      )}
                    </div>

                    <p className="text-xs text-fg-muted leading-relaxed line-clamp-2">
                      {proj.description}
                    </p>

                    <div className="flex flex-wrap gap-1.5 text-[10px] font-mono">
                      <span className="px-2 py-0.5 rounded-md bg-surface-2 text-fg-muted border border-border-subtle">
                        {proj.category}
                      </span>
                      {latest && (
                        <span className="px-2 py-0.5 rounded-md bg-surface-2 text-fg-secondary border border-border-subtle">
                          {latest.size_mb} MB
                        </span>
                      )}
                      {isRunning && (
                        <span className="px-2 py-0.5 rounded-md bg-orange-500/15 text-orange-700 dark:text-orange-300 border border-orange-500/30">
                          ● Running
                        </span>
                      )}
                    </div>
                  </div>

                  <div className="flex items-center justify-between pt-3 border-t border-border-subtle">
                    <span className="text-xs text-fg-muted group-hover:text-fg-secondary transition-colors">
                      Details &amp; Versions
                    </span>
                    <span className="inline-flex items-center gap-1 text-xs font-semibold text-orange-600 dark:text-orange-400 group-hover:translate-x-0.5 transition-transform">
                      Open <ArrowRight className="w-3.5 h-3.5" />
                    </span>
                  </div>
                </div>
              );
            })}
          </div>
        </section>

        {/* Compact Custom Binary Import Bar */}
        <section className="rounded-2xl border border-border-subtle bg-surface shadow-card p-4 flex flex-col md:flex-row items-stretch md:items-center gap-4">
          <form onSubmit={handleUrlSubmit} className="flex-1 flex gap-2">
            <div className="relative flex-1">
              <Link2 className="w-3.5 h-3.5 text-fg-faint absolute left-3 top-2.5" />
              <input
                type="url"
                value={urlInput}
                onChange={(e) => setUrlInput(e.target.value)}
                placeholder="Add any .bin URL (https://.../firmware.bin)"
                className="w-full pl-9 pr-3 py-2 text-xs rounded-xl bg-input border border-border focus:border-orange-500 focus:outline-none text-fg placeholder:text-fg-faint"
              />
            </div>
            <button
              type="submit"
              disabled={urlBusy || !urlInput.trim()}
              className="px-3.5 py-2 rounded-xl text-xs font-semibold bg-surface-2 hover:bg-surface-3 text-fg border border-border disabled:opacity-40 cursor-pointer"
            >
              {urlBusy ? "Loading..." : "Load URL"}
            </button>
          </form>

          <div
            onDragOver={(e) => {
              e.preventDefault();
              setDragOver(true);
            }}
            onDragLeave={() => setDragOver(false)}
            onDrop={handleDrop}
            onClick={() => fileRef.current?.click()}
            className={`px-4 py-2 rounded-xl border border-dashed flex items-center justify-center gap-2 text-xs cursor-pointer transition-colors ${
              dragOver
                ? "border-orange-500 bg-orange-500/10 text-orange-700 dark:text-orange-200"
                : "border-border-strong hover:border-orange-500/60 text-fg-secondary bg-surface-2/60"
            }`}
          >
            <Upload className="w-3.5 h-3.5 text-orange-500" />
            <span>Drop or select `.bin` / `.elf`</span>
            <input
              ref={fileRef}
              type="file"
              accept=".bin,.elf"
              className="hidden"
              onChange={async (e) => {
                const file = e.target.files?.[0];
                if (file) await onUploadFile(file);
                e.target.value = "";
              }}
            />
          </div>
        </section>
      </main>
    </div>
  );
};
