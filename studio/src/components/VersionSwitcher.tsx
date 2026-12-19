import React, { useEffect, useRef, useState } from "react";
import {
  Check,
  CheckCircle2,
  ChevronDown,
  Download,
  ExternalLink,
  Hammer,
  Play,
  Trash2,
} from "lucide-react";
import { DownloadProgress, LocalFirmware, MatosStatus, UnifiedFirmware } from "../types";

interface Props {
  project: UnifiedFirmware;
  activeVersion: LocalFirmware | null;
  runningFilename: string | null;
  matos: MatosStatus | null;
  buildingMatos: boolean;
  buildLog: string;
  downloadProgress?: DownloadProgress;
  onSelectVersion: (fw: LocalFirmware) => void;
  onLaunchVersion: (fw: LocalFirmware) => void;
  onBuildMatos: () => void;
  onDownloadLatest: (catalogId: string) => void;
  onDeleteVersion: (filename: string) => void;
}

export const VersionSwitcher: React.FC<Props> = ({
  project,
  activeVersion,
  runningFilename,
  matos,
  buildingMatos,
  buildLog,
  downloadProgress,
  onSelectVersion,
  onLaunchVersion,
  onBuildMatos,
  onDownloadLatest,
  onDeleteVersion,
}) => {
  const [open, setOpen] = useState(false);
  const wrapRef = useRef<HTMLDivElement | null>(null);

  useEffect(() => {
    if (!open) return;
    const onDocClick = (e: MouseEvent) => {
      if (wrapRef.current && !wrapRef.current.contains(e.target as Node)) {
        setOpen(false);
      }
    };
    const onKey = (e: KeyboardEvent) => {
      if (e.key === "Escape") setOpen(false);
    };
    document.addEventListener("mousedown", onDocClick);
    window.addEventListener("keydown", onKey);
    return () => {
      document.removeEventListener("mousedown", onDocClick);
      window.removeEventListener("keydown", onKey);
    };
  }, [open]);

  const isMatos = project.id === "matos";
  const isCatalog = project.kind === "catalog";
  const isDownloading = Boolean(downloadProgress && downloadProgress.percent < 100);
  const updateAvail = Boolean(project.update_available && project.latest_remote_version);

  const activeLabel = activeVersion
    ? activeVersion.meta?.version
      ? `v${activeVersion.meta.version}`
      : isMatos && matos?.ota_sha
      ? `build #${matos.ota_sha.slice(0, 6)}`
      : activeVersion.filename
    : "No version";

  return (
    <div ref={wrapRef} className="relative">
      <button
        type="button"
        onClick={() => setOpen((o) => !o)}
        className={`inline-flex items-center gap-1.5 px-2.5 py-1 rounded-lg text-[11px] font-mono border transition-colors cursor-pointer ${
          open
            ? "bg-surface-2 text-fg border-orange-500/60"
            : "bg-surface hover:bg-surface-2 text-fg-secondary border-border"
        }`}
        title="Switch or update version (applies to Develop & Companion)"
      >
        <span className="truncate max-w-[130px]">{activeLabel}</span>
        {updateAvail && (
          <span className="w-1.5 h-1.5 rounded-full bg-amber-500 shrink-0" title="Update available" />
        )}
        <ChevronDown className={`w-3 h-3 text-fg-muted transition-transform ${open ? "rotate-180" : ""}`} />
      </button>

      {open && (
        <div className="absolute left-0 top-full mt-2 w-80 sm:w-96 rounded-2xl border border-border bg-surface shadow-popover z-50 overflow-hidden">
          {/* Header & Primary Action */}
          <div className="p-3.5 border-b border-border-subtle bg-surface-2/60 space-y-2.5">
            <div className="flex items-start justify-between gap-2">
              <div className="min-w-0">
                <div className="text-xs font-bold text-fg flex items-center gap-1.5">
                  <span className="truncate">{project.name}</span>
                  <span className="text-[10px] font-mono px-1.5 py-0.5 rounded bg-surface-3 text-fg-muted">
                    {project.category}
                  </span>
                </div>
                <p className="text-[11px] text-fg-muted mt-0.5 leading-snug">
                  Selected version applies across <strong>Develop</strong> &amp; <strong>Companion</strong>.
                </p>
              </div>
              {project.homepage && (
                <a
                  href={project.homepage}
                  target="_blank"
                  rel="noreferrer"
                  className="p-1.5 rounded-lg bg-surface hover:bg-surface-3 text-fg-muted hover:text-fg border border-border-subtle shrink-0"
                  title="Open project page"
                >
                  <ExternalLink className="w-3.5 h-3.5" />
                </a>
              )}
            </div>

            {isMatos ? (
              <div className="flex items-center justify-between gap-2">
                <span className="text-[11px] font-mono text-fg-muted truncate">
                  {buildingMatos ? buildLog || "Building MatOS..." : matos?.ota_ready ? `OTA #${matos.ota_sha}` : "Not built yet"}
                </span>
                <button
                  type="button"
                  disabled={buildingMatos || !matos?.idf_installed}
                  onClick={() => {
                    onBuildMatos();
                    setOpen(false);
                  }}
                  className="inline-flex items-center gap-1.5 px-2.5 py-1 rounded-lg text-[11px] font-bold bg-orange-500 hover:bg-orange-600 dark:hover:bg-orange-400 text-white disabled:opacity-40 cursor-pointer shrink-0"
                >
                  <Hammer className={`w-3 h-3 ${buildingMatos ? "animate-spin" : ""}`} />
                  {buildingMatos ? "Building..." : "Rebuild"}
                </button>
              </div>
            ) : isCatalog ? (
              <div className="space-y-1.5">
                {project.installed && !updateAvail ? (
                  <div className="inline-flex items-center gap-1.5 text-[11px] font-semibold text-emerald-700 dark:text-emerald-300">
                    <CheckCircle2 className="w-3.5 h-3.5" />
                    Latest version installed
                    {project.latest_remote_version && (
                      <span className="font-mono text-emerald-600 dark:text-emerald-400/80">
                        (v{project.latest_remote_version})
                      </span>
                    )}
                  </div>
                ) : (
                  <button
                    type="button"
                    disabled={isDownloading}
                    onClick={() => onDownloadLatest(project.id)}
                    className="w-full inline-flex items-center justify-center gap-1.5 py-1.5 px-3 rounded-lg text-[11px] font-bold bg-amber-500/15 hover:bg-amber-500/25 text-amber-700 dark:text-amber-200 border border-amber-500/35 disabled:opacity-50 cursor-pointer"
                  >
                    <Download className="w-3.5 h-3.5" />
                    {isDownloading
                      ? `Downloading... ${downloadProgress?.percent ?? 0}%`
                      : updateAvail
                      ? `Download Update v${project.latest_remote_version}`
                      : "Download Latest Release"}
                  </button>
                )}
              </div>
            ) : null}
          </div>

          {/* Installed Versions List */}
          <div className="p-2 max-h-72 overflow-y-auto space-y-1">
            <div className="px-2 py-1 text-[10px] font-semibold uppercase tracking-wider text-fg-muted">
              Installed Versions ({project.versions.length})
            </div>

            {project.versions.length === 0 ? (
              <div className="px-3 py-4 text-center text-xs text-fg-muted">
                No local binary available yet.
              </div>
            ) : (
              project.versions.map((fw) => {
                const isSelected = activeVersion?.filename === fw.filename;
                const isRunning = runningFilename === fw.filename;
                return (
                  <div
                    key={fw.filename}
                    onClick={() => {
                      onSelectVersion(fw);
                      setOpen(false);
                    }}
                    className={`rounded-xl px-2.5 py-2 flex items-center justify-between gap-2 border transition-colors cursor-pointer ${
                      isSelected
                        ? "bg-orange-500/10 border-orange-500/40"
                        : "bg-surface-2/40 border-transparent hover:bg-surface-2 hover:border-border-subtle"
                    }`}
                  >
                    <div className="min-w-0 flex items-center gap-2">
                      <div
                        className={`w-4 h-4 rounded-full flex items-center justify-center shrink-0 ${
                          isSelected ? "bg-orange-500 text-white" : "border border-border-strong"
                        }`}
                      >
                        {isSelected && <Check className="w-2.5 h-2.5 stroke-[3]" />}
                      </div>
                      <div className="min-w-0">
                        <div className="text-xs font-mono font-semibold text-fg truncate flex items-center gap-1.5">
                          <span>{fw.meta?.version ? `v${fw.meta.version}` : fw.filename}</span>
                          {isRunning && (
                            <span className="text-[9px] px-1.5 py-0.2 rounded-full bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/30">
                              LIVE
                            </span>
                          )}
                        </div>
                        <div className="text-[10px] font-mono text-fg-muted truncate">
                          {fw.filename} · {fw.size_mb} MB
                          {fw.elf_path ? " · +ELF" : ""}
                        </div>
                      </div>
                    </div>

                    <div className="flex items-center gap-1 shrink-0" onClick={(e) => e.stopPropagation()}>
                      {!isRunning && (
                        <button
                          type="button"
                          onClick={() => {
                            onLaunchVersion(fw);
                            setOpen(false);
                          }}
                          className="p-1.5 rounded-lg bg-surface-2 hover:bg-orange-500 hover:text-white text-fg-secondary transition-colors cursor-pointer"
                          title="Launch this version in emulator"
                        >
                          <Play className="w-3 h-3 fill-current" />
                        </button>
                      )}
                      {project.versions.length > 1 && !isRunning && (
                        <button
                          type="button"
                          onClick={() => onDeleteVersion(fw.filename)}
                          className="p-1.5 rounded-lg bg-surface-2 hover:bg-rose-500/15 text-fg-muted hover:text-rose-600 dark:hover:text-rose-300 transition-colors cursor-pointer"
                          title="Delete version"
                        >
                          <Trash2 className="w-3 h-3" />
                        </button>
                      )}
                    </div>
                  </div>
                );
              })
            )}
          </div>
        </div>
      )}
    </div>
  );
};
