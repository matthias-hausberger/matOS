import { useEffect, useRef, useState } from "react";
import { ble } from "./ble";
import { audioLevel, pcmToWav } from "./codec";

export interface PttStatus {
  ptt_active: boolean;
  active_source: string | null;
  sample_rate: number;
  rms_level: number;
  wave_history: number[];
  packets_received: number;
  bytes_received: number;
  has_recording: boolean;
  recording_duration_s: number;
  recording_at: number | null;
  recording_url: string | null;
}

export const EMPTY_PTT: PttStatus = {
  ptt_active: false,
  active_source: null,
  sample_rate: 16000,
  rms_level: 0,
  wave_history: new Array(24).fill(0),
  packets_received: 0,
  bytes_received: 0,
  has_recording: false,
  recording_duration_s: 0,
  recording_at: null,
  recording_url: null,
};

const MAX_RECORDING_SAMPLES = 16000 * 30;

/** Plays 16-bit PCM chunks back-to-back. */
export class PcmPlayer {
  private ctx: AudioContext | null = null;
  private next = 0;
  play(pcm: Int16Array, rate: number) {
    if (!pcm.length || rate < 4000) return;
    if (!this.ctx) this.ctx = new AudioContext();
    const ctx = this.ctx;
    if (ctx.state === "suspended") ctx.resume().catch(() => {});
    const buf = ctx.createBuffer(1, pcm.length, rate);
    const ch = buf.getChannelData(0);
    for (let i = 0; i < pcm.length; i++) ch[i] = pcm[i] / 32768;
    const src = ctx.createBufferSource();
    src.buffer = buf;
    src.connect(ctx.destination);
    const startAt = Math.max(ctx.currentTime + 0.02, this.next);
    src.start(startAt);
    this.next = startAt + buf.duration;
  }
}

/**
 * Push-to-Talk audio arriving over Bluetooth: live level, latest recording as WAV, optional monitoring,
 * and `onPtt` (start/stop) so local development can trigger the Wispr Flow hotkey.
 */
export function useBlePtt(monitor: boolean, onPtt?: (pressed: boolean) => void): PttStatus {
  const [status, setStatus] = useState<PttStatus>(EMPTY_PTT);
  const monitorRef = useRef(monitor);
  const onPttRef = useRef(onPtt);
  monitorRef.current = monitor;
  onPttRef.current = onPtt;

  useEffect(() => {
    const player = new PcmPlayer();
    let chunks: Int16Array[] = [];
    let samples = 0;
    let lastPacket = 0;
    let active = false;
    let url: string | null = null;
    let live: PttStatus = { ...EMPTY_PTT };
    let frame = 0;

    const publish = () => {
      if (frame) return;
      frame = requestAnimationFrame(() => {
        frame = 0;
        setStatus({ ...live });
      });
    };

    const finish = () => {
      if (!active) return;
      active = false;
      onPttRef.current?.(false);
      if (samples > 160) {
        const pcm = new Int16Array(samples);
        let off = 0;
        for (const c of chunks) {
          pcm.set(c, off);
          off += c.length;
        }
        if (url) URL.revokeObjectURL(url);
        url = URL.createObjectURL(pcmToWav(pcm, live.sample_rate));
        live = {
          ...live,
          has_recording: true,
          recording_duration_s: Math.round((samples / live.sample_rate) * 100) / 100,
          recording_at: Date.now() / 1000,
          recording_url: url,
        };
      }
      chunks = [];
      samples = 0;
      live = { ...live, ptt_active: false, rms_level: 0, wave_history: new Array(24).fill(0) };
      publish();
    };

    const off = ble.audio.on((pkt) => {
      if (pkt.end) {
        finish();
        return;
      }
      if (!active && pkt.active) {
        active = true;
        chunks = [];
        samples = 0;
        onPttRef.current?.(true);
      }
      lastPacket = performance.now();
      const level = pkt.pcm.length ? audioLevel(pkt.pcm) : live.rms_level;
      if (pkt.pcm.length && samples < MAX_RECORDING_SAMPLES) {
        chunks.push(pkt.pcm);
        samples += pkt.pcm.length;
      }
      if (monitorRef.current) player.play(pkt.pcm, pkt.rate);
      live = {
        ...live,
        ptt_active: active,
        active_source: `Bluetooth (${ble.current.name ?? "stick"})`,
        sample_rate: pkt.rate,
        rms_level: Math.round(level * 1000) / 1000,
        wave_history: [...live.wave_history.slice(1), Math.round(level * 1000) / 1000],
        packets_received: live.packets_received + 1,
        bytes_received: live.bytes_received + pkt.pcm.length * 2,
      };
      publish();
    });

    // A lost "end" packet must not leave the microphone (or the Wispr hotkey) stuck on
    const watchdog = window.setInterval(() => {
      if (active && performance.now() - lastPacket > 350) finish();
    }, 150);

    return () => {
      off();
      window.clearInterval(watchdog);
      if (frame) cancelAnimationFrame(frame);
      if (active) onPttRef.current?.(false);
      if (url) URL.revokeObjectURL(url);
    };
  }, []);

  return status;
}
