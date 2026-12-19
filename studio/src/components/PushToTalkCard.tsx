import React, { useEffect, useRef, useState } from "react";
import {
  Download,
  Mic,
  Pause,
  Play,
  Settings2,
  Sparkles,
  Square,
  Volume2,
  VolumeX,
} from "lucide-react";
import { IS_WEB, LOCAL_ONLY_HINT } from "../companion/env";
import type { PttStatus } from "../companion/ptt";
import { DeviceConfig } from "./settings/types";

interface Props {
  companion: PttStatus;
  cfg: DeviceConfig | null;
  monitorEnabled: boolean;
  onToggleMonitor: () => void;
  onOpenSettings: () => void;
  className?: string;
}

/** Dedicated Push-to-Talk Microphone tool card with live waveform, recording replay, and Voice & Wispr Settings link. */
export const PushToTalkCard: React.FC<Props> = ({
  companion,
  cfg,
  monitorEnabled,
  onToggleMonitor,
  onOpenSettings,
  className = "",
}) => {
  const audioRef = useRef<HTMLAudioElement | null>(null);
  const [audioPlaying, setAudioPlaying] = useState(false);
  const [audioCurrent, setAudioCurrent] = useState(0);
  const [audioDuration, setAudioDuration] = useState(0);

  useEffect(() => {
    setAudioPlaying(false);
    setAudioCurrent(0);
    setAudioDuration(companion?.recording_duration_s ?? 0);
    if (audioRef.current) {
      audioRef.current.pause();
      audioRef.current.currentTime = 0;
      audioRef.current.load();
    }
  }, [companion?.recording_at, companion?.recording_duration_s]);

  const formatAudioTime = (s: number) => {
    const safe = Number.isFinite(s) && s >= 0 ? s : 0;
    const mins = Math.floor(safe / 60);
    const secs = (safe % 60).toFixed(1).padStart(4, "0");
    return `${mins}:${secs}`;
  };

  const togglePlayback = () => {
    const el = audioRef.current;
    if (!el) return;
    if (audioPlaying) el.pause();
    else el.play().catch(() => {});
  };

  const stopPlayback = () => {
    const el = audioRef.current;
    if (!el) return;
    el.pause();
    el.currentTime = 0;
    setAudioCurrent(0);
    setAudioPlaying(false);
  };

  const ptt = companion?.ptt_active ?? false;
  const rms = companion?.rms_level ?? 0;
  const recordingUrl = companion.recording_url;
  const bars = 24;

  return (
    <section
      className={`rounded-2xl border border-border-subtle bg-surface shadow-card p-5 flex flex-col justify-between gap-4 ${className}`}
    >
      <div className="space-y-4">
        <div className="flex flex-wrap items-center justify-between gap-2">
          <div className="flex items-center gap-2.5">
            <div
              className={`w-9 h-9 rounded-xl flex items-center justify-center border transition-all ${
                ptt
                  ? "bg-rose-500/15 border-rose-500/45 text-rose-600 dark:text-rose-400 shadow-[0_0_20px_rgba(244,63,94,0.22)]"
                  : "bg-surface-2 border-border-subtle text-orange-500"
              }`}
            >
              <Mic className="w-4 h-4" />
            </div>
            <div>
              <h3 className="text-sm font-bold text-fg">Push-to-Talk Microphone</h3>
              <p className="text-[11px] font-mono text-fg-muted">
                Hold M5 on the stick · {IS_WEB ? "Bluetooth" : "Bluetooth & Wi-Fi"}
              </p>
            </div>
          </div>

          <div className="flex items-center gap-2">
            <button
              type="button"
              onClick={onToggleMonitor}
              className={`inline-flex items-center gap-1.5 px-2.5 py-1 rounded-full text-[11px] font-semibold border transition-colors cursor-pointer ${
                monitorEnabled
                  ? "bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border-emerald-500/35"
                  : "bg-surface-2 text-fg-muted border-border-subtle hover:text-fg"
              }`}
            >
              {monitorEnabled ? <Volume2 className="w-3 h-3" /> : <VolumeX className="w-3 h-3" />}
              {monitorEnabled ? "Listen ON" : "Listen OFF"}
            </button>
            <span
              className={`text-[11px] font-mono font-bold px-2.5 py-1 rounded-full border ${
                ptt
                  ? "bg-rose-500/15 text-rose-700 dark:text-rose-300 border-rose-500/40 animate-pulse"
                  : "bg-surface-2 text-fg-muted border-border-subtle"
              }`}
            >
              {ptt ? "● ON AIR" : "STANDBY"}
            </span>
          </div>
        </div>

        <div className="grid grid-cols-1 lg:grid-cols-2 gap-4">
          {/* Live Waveform */}
          <div className="rounded-xl bg-surface-2/75 border border-border-subtle p-4 space-y-3">
            <div className="flex items-center justify-between text-[11px] font-mono">
              <span className="text-fg-muted">Live Waveform</span>
              <span className={ptt ? "text-emerald-600 dark:text-emerald-300 font-bold" : "text-fg-muted"}>
                Level: {Math.round(rms * 100)}%
              </span>
            </div>
            <div className="flex items-center justify-between gap-1 h-14 px-1">
              {Array.from({ length: bars }).map((_, idx) => {
                const hist = companion?.wave_history;
                const val = hist && hist.length === bars ? hist[idx] : ptt ? rms : 0;
                const pct = Math.max(8, Math.min(100, Math.round(val * 100)));
                const color =
                  val >= 0.78
                    ? "bg-rose-500 shadow-[0_0_8px_rgba(244,63,94,0.45)]"
                    : val >= 0.42
                    ? "bg-amber-400"
                    : val >= 0.08
                    ? "bg-emerald-500"
                    : "bg-surface-3";
                return (
                  <div
                    key={idx}
                    className={`flex-1 rounded-full transition-all duration-75 ${color}`}
                    style={{ height: `${pct}%` }}
                  />
                );
              })}
            </div>
            <div className="flex items-center justify-between text-[11px] font-mono text-fg-muted">
              <span>Source: {companion?.active_source || "Waiting for M5…"}</span>
              <span>
                {companion?.packets_received ?? 0} Pkts · {((companion?.bytes_received ?? 0) / 1024).toFixed(1)} KB
              </span>
            </div>
          </div>

          {/* Latest Recording Replay */}
          <div className="flex flex-col justify-between gap-3">
            <div className="rounded-xl bg-surface-2/55 border border-border-subtle p-4 space-y-2.5 flex-1 flex flex-col justify-center">
              <div className="flex items-center justify-between gap-3">
                <div className="text-xs min-w-0">
                  <div className="font-semibold text-fg flex items-center gap-2">
                    <span className="truncate">Latest PTT Recording</span>
                    {audioPlaying && (
                      <span className="text-[10px] font-mono px-1.5 py-0.5 rounded bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border border-emerald-500/35 animate-pulse">
                        PLAYING
                      </span>
                    )}
                  </div>
                  <div className="text-[11px] font-mono text-fg-muted truncate">
                    {companion?.has_recording
                      ? `${formatAudioTime(audioCurrent)} / ${formatAudioTime(
                          audioDuration || companion.recording_duration_s
                        )} · ${companion.sample_rate / 1000} kHz WAV`
                      : "No recording yet — hold M5 in Mic PTT"}
                  </div>
                </div>
                {companion?.has_recording && recordingUrl && (
                  <div className="flex items-center gap-1.5 shrink-0">
                    <button
                      type="button"
                      onClick={togglePlayback}
                      className={`inline-flex items-center gap-1 px-2.5 py-1.5 rounded-lg text-xs font-semibold border cursor-pointer ${
                        audioPlaying
                          ? "bg-amber-500/15 text-amber-800 dark:text-amber-200 border-amber-500/40"
                          : "bg-emerald-500/15 text-emerald-700 dark:text-emerald-300 border-emerald-500/30"
                      }`}
                    >
                      {audioPlaying ? (
                        <>
                          <Pause className="w-3 h-3 fill-current" />
                          Pause
                        </>
                      ) : (
                        <>
                          <Play className="w-3 h-3 fill-current" />
                          Play
                        </>
                      )}
                    </button>
                    {(audioPlaying || audioCurrent > 0) && (
                      <button
                        type="button"
                        onClick={stopPlayback}
                        className="p-1.5 rounded-lg bg-surface hover:bg-surface-3 text-fg-secondary border border-border cursor-pointer"
                        title="Stop"
                      >
                        <Square className="w-3 h-3 fill-current" />
                      </button>
                    )}
                    <a
                      href={recordingUrl}
                      download="matos-ptt.wav"
                      className="p-1.5 rounded-lg bg-surface hover:bg-surface-3 text-fg-secondary border border-border"
                      title="Download WAV"
                    >
                      <Download className="w-3.5 h-3.5" />
                    </a>
                  </div>
                )}
              </div>

              {companion?.has_recording && recordingUrl && (
                <>
                  <audio
                    ref={audioRef}
                    src={recordingUrl}
                    preload="metadata"
                    onLoadedMetadata={(e) => {
                      const d = e.currentTarget.duration;
                      if (Number.isFinite(d) && d > 0) setAudioDuration(d);
                    }}
                    onTimeUpdate={(e) => setAudioCurrent(e.currentTarget.currentTime)}
                    onPlay={() => setAudioPlaying(true)}
                    onPause={() => setAudioPlaying(false)}
                    onEnded={() => {
                      setAudioPlaying(false);
                      setAudioCurrent(0);
                    }}
                  />
                  <div
                    onClick={(e) => {
                      const el = audioRef.current;
                      const dur = audioDuration || companion.recording_duration_s;
                      if (!el || !dur) return;
                      const rect = e.currentTarget.getBoundingClientRect();
                      const ratio = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
                      el.currentTime = ratio * dur;
                      setAudioCurrent(el.currentTime);
                    }}
                    className="h-2 w-full rounded-full bg-surface-3 overflow-hidden cursor-pointer"
                    title="Click to seek"
                  >
                    <div
                      className="h-full bg-emerald-500 transition-all duration-75"
                      style={{
                        width: `${Math.min(
                          100,
                          (audioCurrent / Math.max(0.01, audioDuration || companion.recording_duration_s)) * 100
                        )}%`,
                      }}
                    />
                  </div>
                </>
              )}
            </div>

          </div>
        </div>
      </div>

      {/* Consistent Card Footer with Wispr status + Settings button */}
      <div className="pt-3 border-t border-border-subtle flex items-center justify-between gap-2">
        <span
          className="inline-flex items-center gap-1.5 text-[11px] font-mono text-fg-muted"
          title={IS_WEB ? LOCAL_ONLY_HINT : undefined}
        >
          <Sparkles className="w-3.5 h-3.5 text-violet-500" />
          Wispr Flow: {IS_WEB ? "local development only" : cfg?.wispr_enabled ? `ON (${cfg.wispr_hotkey ?? "fn"})` : "OFF"}
        </span>
        <button
          type="button"
          onClick={onOpenSettings}
          className="inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-semibold bg-surface-2 hover:bg-surface-3 text-fg-secondary hover:text-fg border border-border-subtle transition-colors cursor-pointer"
        >
          <Settings2 className="w-3.5 h-3.5" />
          Voice &amp; Wispr Settings
        </button>
      </div>
    </section>
  );
};
