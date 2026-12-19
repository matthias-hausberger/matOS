import React, { useEffect, useRef } from "react";
import { HardwareState } from "../types";

interface Props {
  canvasRef: React.RefObject<HTMLCanvasElement | null>;
  running: boolean;
  poweredOff?: boolean;
  backlight: boolean;
  rotation: number; // 0 | 90 | 180 | 270
  scale: number; // 1.0..3.5
  hardware: HardwareState | null;
  irPulse: boolean;
  onButton: (button: "a" | "b" | "pwr", pressed: boolean) => void;
}

export const M5StickS3Mockup: React.FC<Props> = ({
  canvasRef,
  running,
  poweredOff = false,
  backlight,
  rotation,
  scale,
  hardware,
  irPulse,
  onButton,
}) => {
  const screenW = Math.round(135 * scale);
  const screenH = Math.round(240 * scale);
  const btnA = hardware?.btn_a ?? false;
  const btnB = hardware?.btn_b ?? false;
  const btnPwr = hardware?.btn_pwr ?? false;

  // Draw blank black screen when powered off, or idle splash when emulator is stopped
  const drewIdle = useRef(false);
  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;

    if (poweredOff) {
      ctx.fillStyle = "#000000";
      ctx.fillRect(0, 0, 135, 240);
      return;
    }

    if (!running) {
      ctx.fillStyle = "#080b11";
      ctx.fillRect(0, 0, 135, 240);
      ctx.fillStyle = "#1e293b";
      ctx.fillRect(16, 86, 103, 1);
      ctx.fillRect(16, 152, 103, 1);
      ctx.fillStyle = "#ff6b1a";
      ctx.font = "bold 16px monospace";
      ctx.textAlign = "center";
      ctx.fillText("MatOS", 67, 114);
      ctx.fillStyle = "#64748b";
      ctx.font = "9px monospace";
      ctx.fillText("M5StickS3", 67, 130);
      ctx.fillText("READY", 67, 143);
      drewIdle.current = true;
    }
  }, [running, poweredOff, canvasRef]);

  const shaking = hardware?.imu.shaking ?? false;

  const bindBtn = (btn: "a" | "b" | "pwr") => ({
    onPointerDown: (e: React.PointerEvent) => {
      e.preventDefault();
      (e.currentTarget as HTMLElement).setPointerCapture(e.pointerId);
      onButton(btn, true);
    },
    onPointerUp: (e: React.PointerEvent) => {
      e.preventDefault();
      onButton(btn, false);
    },
    onPointerCancel: () => onButton(btn, false),
  });

  // Container bounding box adapts cleanly when rotated 90° / 270°
  const isLandscape = rotation === 90 || rotation === 270;
  const bodyW = screenW + 38;
  const bodyH = screenH + 104;

  return (
    <div
      className="relative flex items-center justify-center select-none transition-all duration-200"
      style={{
        width: isLandscape ? bodyH + 24 : bodyW + 24,
        height: isLandscape ? bodyW + 24 : bodyH + 24,
      }}
    >
      <div
        className={`relative transition-transform duration-200 ease-out ${
          shaking ? "animate-bounce" : ""
        }`}
        style={{
          transform: `rotate(${rotation}deg)`,
        }}
      >
        {/* Left side button: PWR (M5PM1) */}
        <button
          type="button"
          title="Power / Aux Button (Shortcut: P)"
          {...bindBtn("pwr")}
          className={`absolute -left-2.5 top-[22%] w-2.5 h-11 rounded-l-md border border-slate-700/80 transition-all cursor-pointer ${
            btnPwr
              ? "bg-orange-400 translate-x-0.5 shadow-inner"
              : "bg-slate-800 hover:bg-slate-700 shadow-md"
          }`}
        />

        {/* Right side button: BtnB / KEY2 (GPIO 12) */}
        <button
          type="button"
          title="Side Button B / GPIO 12 (Shortcuts: B, ArrowRight, ArrowDown)"
          {...bindBtn("b")}
          className={`absolute -right-2.5 top-[22%] w-2.5 h-14 rounded-r-md border border-slate-700/80 transition-all cursor-pointer ${
            btnB
              ? "bg-orange-400 -translate-x-0.5 shadow-inner"
              : "bg-slate-800 hover:bg-slate-700 shadow-md"
          }`}
        />

        {/* Main M5StickS3 Orange Body */}
        <div
          className="relative rounded-[22px] p-3.5 shadow-[0_24px_60px_rgba(0,0,0,0.65),inset_0_1px_1px_rgba(255,255,255,0.28)] border border-orange-400/35 flex flex-col items-center justify-between"
          style={{
            width: bodyW,
            height: bodyH,
            background: "linear-gradient(155deg, #ff7726 0%, #f05a10 52%, #c94406 100%)",
          }}
        >
          {/* Top Hat2 & IR / Mic strip */}
          <div className="w-full flex items-center justify-between px-2 pb-1.5">
            <div className="flex items-center gap-1.5">
              <span
                className={`w-2.5 h-2.5 rounded-full border border-black/40 transition-all ${
                  irPulse
                    ? "bg-red-500 shadow-[0_0_10px_#ef4444]"
                    : "bg-[#220a0a]"
                }`}
                title="IR TX/RX Window (GPIO 46 / 42)"
              />
              <span className="text-[9px] font-mono font-semibold tracking-wider text-orange-950/75 uppercase">
                IR
              </span>
            </div>

            <div className="flex items-center gap-1">
              <span className="w-1 h-1 rounded-full bg-orange-950/50" />
              <span className="w-1 h-1 rounded-full bg-orange-950/50" />
              <span className="w-1 h-1 rounded-full bg-orange-950/50" />
              <span className="text-[9px] font-mono font-bold tracking-widest text-orange-950/75 ml-1">
                STICKS3
              </span>
            </div>
          </div>

          {/* Black Glass Display Bezel */}
          <div className="rounded-[12px] bg-[#0b0e14] p-2 shadow-[inset_0_2px_8px_rgba(0,0,0,0.9),0_1px_0_rgba(255,255,255,0.18)] border border-black/80 relative overflow-hidden">
            <canvas
              ref={canvasRef}
              width={135}
              height={240}
              style={{
                width: screenW,
                height: screenH,
                opacity: poweredOff ? 1 : running ? (backlight ? 1 : 0.14) : 0.85,
              }}
              className="block rounded-[4px] bg-black pixel-canvas transition-opacity duration-150"
            />
            {/* Subtle glass reflection */}
            <div className="pointer-events-none absolute inset-0 rounded-[12px] bg-gradient-to-br from-white/[0.06] via-transparent to-transparent" />
          </div>

          {/* Front M5 Main Button (BtnA / GPIO 11) */}
          <div className="w-full flex items-center justify-between pt-2.5 px-1">
            <span className="text-[9px] font-mono font-semibold text-orange-950/70">
              G11
            </span>
            <button
              type="button"
              title="Front Main Button A / GPIO 11 (Shortcuts: Space, Enter)"
              {...bindBtn("a")}
              className={`px-6 py-2 rounded-lg font-mono text-xs font-extrabold tracking-widest border transition-all cursor-pointer ${
                btnA
                  ? "bg-[#1a1f2b] text-orange-400 border-orange-300/60 scale-95 shadow-inner"
                  : "bg-[#141821] text-slate-200 border-black/70 hover:bg-[#1e2433] shadow-[0_3px_0_rgba(0,0,0,0.45)]"
              }`}
            >
              M5
            </button>
            <span className="text-[9px] font-mono font-semibold text-orange-950/70">
              {hardware?.speaker_enable ? "SPK" : "S3"}
            </span>
          </div>
        </div>

        {/* Bottom USB-C & Grove port indicator */}
        <div className="mx-auto mt-1 flex items-center justify-center gap-3 opacity-60">
          <div className="h-1 w-6 rounded-full bg-slate-500" title="Grove Port (G9/G10)" />
          <div className="h-1.5 w-8 rounded-full bg-slate-400" title="USB-C Port" />
        </div>
      </div>
    </div>
  );
};
