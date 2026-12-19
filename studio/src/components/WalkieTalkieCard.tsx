import React, { useEffect, useRef, useState } from "react";
import { Bell, Headphones, Mic, Radio, Volume2, VolumeX } from "lucide-react";
import { ble } from "../companion/ble";
import { useBleState } from "../companion/hooks";

interface WalkieStatus {
  listen: boolean;
  channel: number;
  volume: number;
}

interface Props {
  className?: string;
}

function playWebTone(ctx: AudioContext, freq: number, durationSec: number, startOffsetSec = 0, gainVal = 0.16) {
  const osc = ctx.createOscillator();
  const gain = ctx.createGain();
  osc.type = "sine";
  osc.frequency.value = freq;
  const t0 = ctx.currentTime + startOffsetSec;
  gain.gain.setValueAtTime(0.0001, t0);
  gain.gain.linearRampToValueAtTime(gainVal, t0 + 0.008);
  gain.gain.setValueAtTime(gainVal, t0 + Math.max(0.01, durationSec - 0.01));
  gain.gain.linearRampToValueAtTime(0.0001, t0 + durationSec);
  osc.connect(gain);
  gain.connect(ctx.destination);
  osc.start(t0);
  osc.stop(t0 + durationSec + 0.01);
}

const MIC_GAIN = 4;
const PLAYBACK_GAIN = 4;

function downsampleTo8kInt16(input: Float32Array, inRate: number): Int16Array {
  const ratio = inRate / 8000;
  const outLen = Math.floor(input.length / ratio);
  const out = new Int16Array(outLen);
  for (let i = 0; i < outLen; i++) {
    const start = Math.floor(i * ratio);
    const end = Math.min(input.length, Math.floor((i + 1) * ratio));
    let sum = 0;
    let cnt = 0;
    for (let j = start; j < end; j++) {
      sum += input[j];
      cnt++;
    }
    const sample = cnt > 0 ? sum / cnt : 0;
    const clamped = Math.tanh(sample * MIC_GAIN);
    out[i] = clamped < 0 ? Math.round(clamped * 32768) : Math.round(clamped * 32767);
  }
  return out;
}

const SENDER = "Companion";

export const WalkieTalkieCard: React.FC<Props> = ({ className = "" }) => {
  const bleState = useBleState();
  const [status, setStatus] = useState<WalkieStatus>({ listen: false, channel: ble.walkieChannel, volume: 60 });
  const [talking, setTalking] = useState(false);
  const [rxSender, setRxSender] = useState<string | null>(null);
  const [lastEvent, setLastEvent] = useState<string>("Direct ESP-NOW · CH 1–8");
  const [error, setError] = useState<string | null>(null);
  const [txVu, setTxVu] = useState(0);

  const audioCtxRef = useRef<AudioContext | null>(null);
  const playCursorRef = useRef<number>(0);
  const micStreamRef = useRef<MediaStream | null>(null);
  const micNodeRef = useRef<ScriptProcessorNode | null>(null);
  const micSrcRef = useRef<MediaStreamAudioSourceNode | null>(null);
  const talkingRef = useRef<boolean>(false);
  const sendChainRef = useRef<Promise<void>>(Promise.resolve());

  const ensureAudioCtx = (): AudioContext => {
    if (!audioCtxRef.current) audioCtxRef.current = new AudioContext();
    if (audioCtxRef.current.state === "suspended") audioCtxRef.current.resume().catch(() => {});
    return audioCtxRef.current;
  };

  useEffect(() => {
    if (!bleState.hasWalkie) setStatus((prev) => ({ ...prev, listen: false }));
  }, [bleState.hasWalkie]);

  useEffect(
    () =>
      ble.walkie.on((msg) => {
        if (msg.event === "status") {
          setStatus((prev) => ({
            ...prev,
            listen: msg.listen ?? prev.listen,
            volume: msg.volume ?? prev.volume,
          }));
        } else if (msg.event === "channel") {
          setStatus((prev) => ({ ...prev, channel: msg.channel }));
          setLastEvent(`Stick switched to CH ${msg.channel}`);
        } else if (msg.event === "ptt_start") {
          setRxSender(msg.sender);
          setLastEvent(`Receiving from ${msg.sender} (CH ${msg.channel})`);
        } else if (msg.event === "ptt_end") {
          setRxSender(null);
          setLastEvent(`Roger (${msg.sender})`);
          if (audioCtxRef.current) playWebTone(audioCtxRef.current, 1047, 0.07, 0, 0.14);
        } else if (msg.event === "call_beep") {
          setLastEvent(`Call beep from ${msg.sender} (CH ${msg.channel})`);
          const ctx = ensureAudioCtx();
          playWebTone(ctx, 659, 0.11, 0, 0.2);
          playWebTone(ctx, 880, 0.19, 0.11, 0.22);
        } else if (msg.event === "audio") {
          setRxSender(msg.sender);
          const ctx = ensureAudioCtx();
          const floatBuf = new Float32Array(msg.pcm.length);
          for (let i = 0; i < msg.pcm.length; i++) floatBuf[i] = Math.tanh((msg.pcm[i] / 32768) * PLAYBACK_GAIN);
          const ab = ctx.createBuffer(1, floatBuf.length, 8000);
          ab.copyToChannel(floatBuf, 0);
          const src = ctx.createBufferSource();
          src.buffer = ab;
          src.connect(ctx.destination);
          const now = ctx.currentTime;
          if (playCursorRef.current < now) playCursorRef.current = now + 0.025;
          src.start(playCursorRef.current);
          playCursorRef.current += ab.duration;
        }
      }),
    []
  );

  const run = async (fn: () => Promise<void>) => {
    setError(null);
    try {
      await fn();
    } catch (e) {
      setError(e instanceof Error ? e.message : String(e));
    }
  };

  const setListenAndChannel = (listen: boolean, channel: number) =>
    run(async () => {
      if (listen) ensureAudioCtx();
      await ble.walkieSetListen(listen, channel);
      setStatus((prev) => ({ ...prev, listen, channel }));
      setLastEvent(listen ? `Relay active on CH ${channel} (ESP-NOW ↔ Companion)` : "Listen off (power saving)");
    });

  const setVolume = (volume: number) =>
    run(async () => {
      setStatus((prev) => ({ ...prev, volume }));
      const vol = await ble.walkieSetVolume(volume);
      setStatus((prev) => ({ ...prev, volume: vol }));
    });

  const handleSendBeep = () =>
    run(async () => {
      const ctx = ensureAudioCtx();
      if (!status.listen) await setListenAndChannel(true, status.channel);
      await ble.walkieBeep(SENDER);
      // Play the same 2-tone call beep locally so the sender hears it too
      playWebTone(ctx, 659, 0.11, 0, 0.2);
      playWebTone(ctx, 880, 0.19, 0.11, 0.22);
      setLastEvent(`Beep sent on CH ${status.channel}`);
    });

  const startTalking = async () => {
    if (talkingRef.current) return;
    if (!canUseRelay) {
      setError("Connect the stick over Bluetooth first (MatOS with Walkie-Talkie support).");
      return;
    }
    setError(null);
    try {
      const ctx = ensureAudioCtx();
      const stream = await navigator.mediaDevices.getUserMedia({
        audio: { echoCancellation: true, noiseSuppression: true, autoGainControl: true },
      });
      micStreamRef.current = stream;
      const src = ctx.createMediaStreamSource(stream);
      micSrcRef.current = src;
      const proc = ctx.createScriptProcessor(2048, 1, 1);
      micNodeRef.current = proc;

      if (!status.listen) await ble.walkieSetListen(true, status.channel);
      await ble.walkiePttStart(SENDER);
      talkingRef.current = true;
      setTalking(true);
      setLastEvent(`Talking on CH ${status.channel} (Relay → ESP-NOW)`);

      proc.onaudioprocess = (e) => {
        if (!talkingRef.current) return;
        const input = e.inputBuffer.getChannelData(0);
        let sumSq = 0;
        for (let i = 0; i < input.length; i++) sumSq += input[i] * input[i];
        const rms = Math.sqrt(sumSq / input.length);
        setTxVu(Math.min(100, Math.round(rms * MIC_GAIN * 320)));
        const pcm8k = downsampleTo8kInt16(input, ctx.sampleRate);
        sendChainRef.current = sendChainRef.current.then(() => ble.walkieSendPcm(pcm8k, SENDER)).catch(() => {});
      };

      src.connect(proc);
      proc.connect(ctx.destination);
    } catch (e) {
      setError(e instanceof Error ? e.message : "Microphone access failed");
      talkingRef.current = false;
      setTalking(false);
    }
  };

  const stopTalking = () => {
    if (!talkingRef.current) return;
    talkingRef.current = false;
    setTalking(false);
    setTxVu(0);
    try {
      micNodeRef.current?.disconnect();
      micSrcRef.current?.disconnect();
      micStreamRef.current?.getTracks().forEach((t) => t.stop());
    } catch {
      // ignore
    }
    micNodeRef.current = null;
    micSrcRef.current = null;
    micStreamRef.current = null;
    sendChainRef.current = sendChainRef.current.then(() => ble.walkiePttEnd(SENDER)).catch(() => {});
    if (audioCtxRef.current) playWebTone(audioCtxRef.current, 1568, 0.045, 0, 0.1);
    setLastEvent(`Roger (CH ${status.channel})`);
  };

  const bleConnected = bleState.status === "connected";
  const canUseRelay = bleConnected && bleState.hasWalkie;

  return (
    <section
      className={`rounded-2xl border bg-surface shadow-card p-5 space-y-4 transition-colors ${
        talking
          ? "border-rose-500/60"
          : rxSender
          ? "border-emerald-500/60"
          : status.listen
          ? "border-sky-500/45"
          : "border-border"
      } ${className}`}
    >
      {/* Header */}
      <div className="flex items-start justify-between gap-3">
        <div className="flex items-center gap-2.5 min-w-0">
          <div
            className={`w-9 h-9 rounded-xl border flex items-center justify-center shrink-0 ${
              talking
                ? "bg-rose-500/15 border-rose-500/40 text-rose-500"
                : rxSender
                ? "bg-emerald-500/15 border-emerald-500/40 text-emerald-500"
                : "bg-teal-500/12 border-teal-500/30 text-teal-600 dark:text-teal-400"
            }`}
          >
            <Radio className="w-4.5 h-4.5" />
          </div>
          <div className="min-w-0">
            <h3 className="text-sm font-bold text-fg flex items-center gap-2">
              <span>Walkie-Talkie</span>
              <span className="text-[10px] font-mono px-1.5 py-0.5 rounded-full bg-teal-500/12 text-teal-700 dark:text-teal-300 border border-teal-500/30">
                CH {status.channel}
              </span>
            </h3>
            <p className="text-[11px] text-fg-muted truncate">
              Direct ESP-NOW + BLE Relay · {lastEvent}
            </p>
          </div>
        </div>

        {/* Battery-saving Listen Toggle */}
        <button
          type="button"
          disabled={!canUseRelay}
          onClick={() => setListenAndChannel(!status.listen, status.channel)}
          title={
            canUseRelay
              ? "Toggle the BLE relay on the paired stick (OFF = low-power direct ESP-NOW only)"
              : "Connect the stick over Bluetooth first"
          }
          className={`inline-flex items-center gap-1.5 px-3 py-1.5 rounded-xl text-xs font-bold border transition-colors cursor-pointer disabled:opacity-40 shrink-0 ${
            status.listen
              ? "bg-sky-500 text-white border-sky-500 shadow-xs"
              : "bg-surface-2 text-fg-secondary border-border hover:border-sky-500/40"
          }`}
        >
          {status.listen ? <Volume2 className="w-3.5 h-3.5" /> : <VolumeX className="w-3.5 h-3.5" />}
          {status.listen ? "Listen ON" : "Listen OFF"}
        </button>
      </div>

      {/* Channel Picker (CH 1 - CH 8) */}
      <div className="space-y-1.5">
        <div className="flex items-center justify-between text-[11px] text-fg-muted">
          <span className="font-medium">Radio Channel (ESP-NOW)</span>
          <span className="font-mono text-[10px]">
            {status.listen ? "Relay active" : "Active when Listen ON"}
          </span>
        </div>
        <div className="grid grid-cols-8 gap-1.5">
          {[1, 2, 3, 4, 5, 6, 7, 8].map((ch) => {
            const active = status.channel === ch;
            return (
              <button
                key={ch}
                type="button"
                onClick={() => {
                  if (status.listen && canUseRelay) {
                    setListenAndChannel(true, ch);
                  } else {
                    setStatus((prev) => ({ ...prev, channel: ch }));
                    setLastEvent(`Channel CH ${ch} selected`);
                  }
                }}
                className={`py-1.5 rounded-lg text-xs font-mono font-bold border transition-colors cursor-pointer ${
                  active
                    ? "bg-teal-500 text-white border-teal-500 shadow-xs"
                    : "bg-surface-2/70 text-fg-secondary border-border-subtle hover:border-teal-500/40"
                }`}
              >
                {ch}
              </button>
            );
          })}
        </div>
      </div>

      {/* Stick speaker volume (also adjustable on the stick: Walkie → B → Volume) */}
      <div className="space-y-1.5">
        <div className="flex items-center justify-between text-[11px] text-fg-muted">
          <span className="font-medium">Stick Speaker Volume</span>
          <span className="font-mono text-[10px]">{status.volume}%</span>
        </div>
        <input
          type="range"
          min={10}
          max={100}
          step={10}
          value={status.volume}
          disabled={!canUseRelay}
          onChange={(e) => setStatus((prev) => ({ ...prev, volume: Number(e.target.value) }))}
          onMouseUp={(e) => setVolume(Number((e.target as HTMLInputElement).value))}
          onTouchEnd={(e) => setVolume(Number((e.target as HTMLInputElement).value))}
          onKeyUp={(e) => setVolume(Number((e.target as HTMLInputElement).value))}
          className="w-full accent-teal-500 disabled:opacity-40"
        />
      </div>

      {/* Live RX Banner */}
      {rxSender && (
        <div className="rounded-xl px-3.5 py-2 text-xs font-semibold bg-emerald-500/12 text-emerald-700 dark:text-emerald-300 border border-emerald-500/35 flex items-center gap-2">
          <Headphones className="w-4 h-4 animate-pulse shrink-0" />
          <span>Speaking: {rxSender} (CH {status.channel})</span>
        </div>
      )}

      {/* Actions: Hold to Talk + Beep */}
      <div className="flex items-center gap-2.5">
        <button
          type="button"
          disabled={!canUseRelay}
          onPointerDown={startTalking}
          onPointerUp={stopTalking}
          onPointerLeave={stopTalking}
          onPointerCancel={stopTalking}
          className={`flex-1 py-3 px-4 rounded-xl text-xs font-bold flex items-center justify-center gap-2 border transition-all select-none cursor-pointer disabled:opacity-40 ${
            talking
              ? "bg-rose-500 text-white border-rose-500 shadow-md scale-[0.99]"
              : "bg-teal-500/12 hover:bg-teal-500/20 text-teal-700 dark:text-teal-300 border-teal-500/35"
          }`}
        >
          <Mic className={`w-4 h-4 ${talking ? "animate-pulse" : ""}`} />
          <span>{talking ? `Talking… (${txVu}%)` : "Hold to Talk"}</span>
        </button>

        <button
          type="button"
          disabled={!canUseRelay}
          onClick={handleSendBeep}
          className="py-3 px-4 rounded-xl text-xs font-bold inline-flex items-center gap-1.5 bg-amber-500/12 hover:bg-amber-500/20 text-amber-700 dark:text-amber-300 border border-amber-500/35 disabled:opacity-40 cursor-pointer transition-colors"
          title="Send a 2-tone call beep to your stick and all sticks on this channel"
        >
          <Bell className="w-4 h-4" />
          Beep
        </button>
      </div>

      {!canUseRelay && (
        <div className="rounded-xl px-3 py-2 text-[11px] bg-surface-2/60 border border-border-subtle text-fg-muted">
          {!bleConnected
            ? "Connect your stick over Bluetooth to talk from this computer (stick-to-stick ESP-NOW works without it)."
            : "Update the stick firmware to enable the Walkie-Talkie relay."}
        </div>
      )}

      {error && (
        <div className="rounded-xl px-3 py-2 text-xs bg-rose-500/10 text-rose-700 dark:text-rose-300 border border-rose-500/30">
          {error}
        </div>
      )}
    </section>
  );
};
