import React, { useEffect, useRef } from "react";
import * as THREE from "three";
import { HardwareState } from "../types";

interface Props {
  sourceCanvasRef: React.RefObject<HTMLCanvasElement | null>;
  running: boolean;
  poweredOff: boolean;
  backlight: boolean;
  scale: number;
  hardware: HardwareState | null;
  irPulse: boolean;
  onButton: (button: "a" | "b" | "pwr", pressed: boolean) => void;
  onImuChange: (patch: { pitch?: number; roll?: number; yaw?: number; shake?: boolean }) => void;
}

const DEG2RAD = Math.PI / 180;

export const M5StickS3ThreeView: React.FC<Props> = ({
  sourceCanvasRef,
  running,
  poweredOff,
  backlight,
  scale,
  hardware,
  irPulse,
  onButton,
  onImuChange,
}) => {
  const mountRef = useRef<HTMLDivElement | null>(null);
  const draggingRef = useRef(false);
  const activeBtnRef = useRef<"a" | "b" | "pwr" | null>(null);
  const anglesRef = useRef({ pitch: 0, roll: 0, yaw: 0 });
  const scaleRef = useRef(scale);
  const hwRef = useRef(hardware);
  const stateRef = useRef({ running, poweredOff, backlight, irPulse });
  const callbacksRef = useRef({ onButton, onImuChange });

  scaleRef.current = scale;
  hwRef.current = hardware;
  stateRef.current = { running, poweredOff, backlight, irPulse };
  callbacksRef.current = { onButton, onImuChange };

  // Sync external IMU changes (sliders / WASD / presets) into 3D orientation when not dragging
  useEffect(() => {
    if (!draggingRef.current && hardware?.imu) {
      anglesRef.current.pitch = hardware.imu.pitch;
      anglesRef.current.roll = hardware.imu.roll;
      anglesRef.current.yaw = hardware.imu.yaw;
    }
  }, [hardware?.imu.pitch, hardware?.imu.roll, hardware?.imu.yaw]);

  useEffect(() => {
    const container = mountRef.current;
    const srcCanvas = sourceCanvasRef.current;
    if (!container || !srcCanvas) return;

    const scene = new THREE.Scene();

    const camera = new THREE.PerspectiveCamera(
      36,
      Math.max(1, container.clientWidth) / Math.max(1, container.clientHeight),
      0.1,
      100
    );
    camera.position.set(0, 0.2, 8.2);

    const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
    renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
    renderer.setSize(container.clientWidth, container.clientHeight);
    renderer.toneMapping = THREE.ACESFilmicToneMapping;
    renderer.toneMappingExposure = 1.1;
    container.innerHTML = "";
    container.appendChild(renderer.domElement);

    // Studio Lighting
    scene.add(new THREE.AmbientLight(0xffffff, 0.75));
    const keyLight = new THREE.DirectionalLight(0xfff5e8, 1.8);
    keyLight.position.set(4, 6, 7);
    scene.add(keyLight);

    const rimLight = new THREE.DirectionalLight(0x60a5fa, 0.85);
    rimLight.position.set(-5, -2, -4);
    scene.add(rimLight);

    const fillLight = new THREE.DirectionalLight(0xff8c42, 0.45);
    fillLight.position.set(-4, 3, 4);
    scene.add(fillLight);

    // M5StickS3 3D Hardware Group (true proportions: 24mm x 48mm x 15mm -> 2.4 x 4.8 x 1.5)
    const stick = new THREE.Group();
    scene.add(stick);

    // Rounded-look matte M5Stack orange body
    const bodyMat = new THREE.MeshStandardMaterial({
      color: 0xf46012,
      roughness: 0.42,
      metalness: 0.08,
    });
    const darkMat = new THREE.MeshStandardMaterial({
      color: 0x11151f,
      roughness: 0.35,
      metalness: 0.25,
    });
    const btnMat = new THREE.MeshStandardMaterial({
      color: 0x1d2331,
      roughness: 0.45,
      metalness: 0.2,
    });
    const btnPressedMat = new THREE.MeshStandardMaterial({
      color: 0xff8a3d,
      roughness: 0.3,
      metalness: 0.15,
    });

    const body = new THREE.Mesh(new THREE.BoxGeometry(2.4, 4.8, 1.35), bodyMat);
    stick.add(body);

    // Dark front glass bezel
    const bezel = new THREE.Mesh(new THREE.BoxGeometry(2.02, 3.32, 0.08), darkMat);
    bezel.position.set(0, 0.26, 0.67);
    stick.add(bezel);

    // Live 135x240 ST7789 Canvas Texture
    const screenTex = new THREE.CanvasTexture(srcCanvas);
    screenTex.magFilter = THREE.NearestFilter;
    screenTex.minFilter = THREE.LinearFilter;
    screenTex.colorSpace = THREE.SRGBColorSpace;

    const screenMat = new THREE.MeshBasicMaterial({ map: screenTex });
    const screenMesh = new THREE.Mesh(new THREE.PlaneGeometry(1.74, 3.09), screenMat);
    screenMesh.position.set(0, 0.26, 0.72);
    stick.add(screenMesh);

    // Top IR Lens
    const irMat = new THREE.MeshStandardMaterial({
      color: 0x2a0808,
      emissive: 0x000000,
      roughness: 0.2,
      metalness: 0.5,
    });
    const irLens = new THREE.Mesh(new THREE.CylinderGeometry(0.11, 0.11, 0.06, 20), irMat);
    irLens.rotation.x = Math.PI / 2;
    irLens.position.set(-0.72, 2.12, 0.68);
    stick.add(irLens);

    // Top Hat2 16-pin header accent
    const hatHeader = new THREE.Mesh(new THREE.BoxGeometry(1.65, 0.12, 0.52), darkMat);
    hatHeader.position.set(0, 2.41, 0);
    stick.add(hatHeader);

    // Bottom USB-C & Grove port details
    const usbPort = new THREE.Mesh(new THREE.BoxGeometry(0.68, 0.08, 0.26), darkMat);
    usbPort.position.set(0.35, -2.4, 0);
    stick.add(usbPort);
    const grovePort = new THREE.Mesh(new THREE.BoxGeometry(0.62, 0.08, 0.42), darkMat);
    grovePort.position.set(-0.48, -2.4, 0);
    stick.add(grovePort);

    // Magnetic back plate detail
    const backPlate = new THREE.Mesh(new THREE.BoxGeometry(1.9, 3.6, 0.06), darkMat);
    backPlate.position.set(0, 0, -0.68);
    stick.add(backPlate);

    // Interactive Physical Buttons (tagged with userData.button for raycasting)
    const btnA = new THREE.Mesh(new THREE.BoxGeometry(1.1, 0.52, 0.12), btnMat.clone());
    btnA.position.set(0, -1.82, 0.68);
    btnA.userData = { button: "a" as const };
    stick.add(btnA);

    const btnB = new THREE.Mesh(new THREE.BoxGeometry(0.14, 0.72, 0.34), btnMat.clone());
    btnB.position.set(1.23, 0.95, 0.08);
    btnB.userData = { button: "b" as const };
    stick.add(btnB);

    const btnPwr = new THREE.Mesh(new THREE.BoxGeometry(0.14, 0.56, 0.32), btnMat.clone());
    btnPwr.position.set(-1.23, 0.95, 0.08);
    btnPwr.userData = { button: "pwr" as const };
    stick.add(btnPwr);

    const buttonMeshes = [btnA, btnB, btnPwr];

    // Raycaster & Pointer drag-to-rotate IMU interaction
    const raycaster = new THREE.Raycaster();
    const pointer = new THREE.Vector2();
    let lastX = 0;
    let lastY = 0;
    let lastImuEmit = 0;

    const getHitButton = (e: PointerEvent): "a" | "b" | "pwr" | null => {
      const rect = renderer.domElement.getBoundingClientRect();
      pointer.x = ((e.clientX - rect.left) / rect.width) * 2 - 1;
      pointer.y = -((e.clientY - rect.top) / rect.height) * 2 + 1;
      raycaster.setFromCamera(pointer, camera);
      const hits = raycaster.intersectObjects(buttonMeshes, false);
      return hits.length ? (hits[0].object.userData.button as "a" | "b" | "pwr") : null;
    };

    const clampAngle = (a: number) => {
      let v = ((a + 180) % 360 + 360) % 360 - 180;
      return Math.round(v);
    };

    const onPointerDown = (e: PointerEvent) => {
      e.preventDefault();
      renderer.domElement.setPointerCapture(e.pointerId);
      const hitBtn = getHitButton(e);
      if (hitBtn) {
        activeBtnRef.current = hitBtn;
        callbacksRef.current.onButton(hitBtn, true);
        return;
      }
      draggingRef.current = true;
      lastX = e.clientX;
      lastY = e.clientY;
    };

    const onPointerMove = (e: PointerEvent) => {
      if (!draggingRef.current) return;
      const dx = e.clientX - lastX;
      const dy = e.clientY - lastY;
      lastX = e.clientX;
      lastY = e.clientY;

      // Drag vertically -> Pitch, horizontally -> Roll (or Yaw with Shift)
      anglesRef.current.pitch = clampAngle(anglesRef.current.pitch + dy * 0.65);
      if (e.shiftKey) {
        anglesRef.current.yaw = clampAngle(anglesRef.current.yaw + dx * 0.65);
      } else {
        anglesRef.current.roll = clampAngle(anglesRef.current.roll + dx * 0.65);
      }

      const now = performance.now();
      if (now - lastImuEmit > 33) {
        lastImuEmit = now;
        callbacksRef.current.onImuChange({
          pitch: anglesRef.current.pitch,
          roll: anglesRef.current.roll,
          yaw: anglesRef.current.yaw,
        });
      }
    };

    const onPointerUp = () => {
      if (activeBtnRef.current) {
        callbacksRef.current.onButton(activeBtnRef.current, false);
        activeBtnRef.current = null;
      }
      if (draggingRef.current) {
        draggingRef.current = false;
        callbacksRef.current.onImuChange({
          pitch: anglesRef.current.pitch,
          roll: anglesRef.current.roll,
          yaw: anglesRef.current.yaw,
        });
      }
    };

    renderer.domElement.addEventListener("pointerdown", onPointerDown);
    renderer.domElement.addEventListener("pointermove", onPointerMove);
    renderer.domElement.addEventListener("pointerup", onPointerUp);
    renderer.domElement.addEventListener("pointercancel", onPointerUp);

    const resizeObserver = new ResizeObserver(() => {
      const w = Math.max(1, container.clientWidth);
      const h = Math.max(1, container.clientHeight);
      camera.aspect = w / h;
      camera.updateProjectionMatrix();
      renderer.setSize(w, h);
    });
    resizeObserver.observe(container);

    let rafId = 0;
    const animate = () => {
      rafId = requestAnimationFrame(animate);

      // Update live screen texture & brightness
      screenTex.needsUpdate = true;
      const { running: isRun, poweredOff: isOff, backlight: isBl, irPulse: isIr } = stateRef.current;
      if (isOff) {
        screenMat.color.setRGB(0, 0, 0);
      } else if (isRun && !isBl) {
        screenMat.color.setRGB(0.15, 0.15, 0.15);
      } else {
        screenMat.color.setRGB(1, 1, 1);
      }

      irMat.emissive.setHex(isIr ? 0xff2222 : 0x000000);

      // Zoom via camera Z distance
      const targetZ = Math.max(4.4, Math.min(13.0, 12.2 / Math.max(0.8, scaleRef.current * 0.72)));
      camera.position.z += (targetZ - camera.position.z) * 0.15;

      // Smoothly interpolate 3D orientation to current IMU angles
      const targetRx = anglesRef.current.pitch * DEG2RAD;
      const targetRy = anglesRef.current.roll * DEG2RAD;
      const targetRz = anglesRef.current.yaw * DEG2RAD;
      stick.rotation.x += (targetRx - stick.rotation.x) * 0.25;
      stick.rotation.y += (targetRy - stick.rotation.y) * 0.25;
      stick.rotation.z += (targetRz - stick.rotation.z) * 0.25;

      // Shake visual jitter
      if (hwRef.current?.imu.shaking) {
        stick.position.x = (Math.random() - 0.5) * 0.22;
        stick.position.y = (Math.random() - 0.5) * 0.22;
      } else {
        stick.position.x *= 0.8;
        stick.position.y *= 0.8;
      }

      // Tactile 3D button depression
      const aDown = hwRef.current?.btn_a ?? false;
      const bDown = hwRef.current?.btn_b ?? false;
      const pDown = hwRef.current?.btn_pwr ?? false;
      btnA.position.z = aDown ? 0.63 : 0.68;
      btnA.material = aDown ? btnPressedMat : btnMat;
      btnB.position.x = bDown ? 1.18 : 1.23;
      btnB.material = bDown ? btnPressedMat : btnMat;
      btnPwr.position.x = pDown ? -1.18 : -1.23;
      btnPwr.material = pDown ? btnPressedMat : btnMat;

      renderer.render(scene, camera);
    };
    animate();

    return () => {
      cancelAnimationFrame(rafId);
      resizeObserver.disconnect();
      renderer.domElement.removeEventListener("pointerdown", onPointerDown);
      renderer.domElement.removeEventListener("pointermove", onPointerMove);
      renderer.domElement.removeEventListener("pointerup", onPointerUp);
      renderer.domElement.removeEventListener("pointercancel", onPointerUp);
      screenTex.dispose();
      renderer.dispose();
    };
  }, [sourceCanvasRef]);

  return (
    <div className="relative w-full h-full flex items-center justify-center">
      <div ref={mountRef} className="w-full h-full cursor-grab active:cursor-grabbing" />
      <div className="pointer-events-none absolute bottom-3 left-1/2 -translate-x-1/2 px-3 py-1 rounded-full bg-chrome border border-border-subtle text-[11px] font-mono text-fg-secondary backdrop-blur-sm shadow-sm">
        Drag: rotate (BMI270 IMU) · Shift+drag: yaw · Buttons are clickable
      </div>
    </div>
  );
};
