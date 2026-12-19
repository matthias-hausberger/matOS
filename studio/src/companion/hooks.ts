import { useEffect, useState, useSyncExternalStore } from "react";
import { ble, BleState } from "./ble";
import { serial, SerialLine, SerialState } from "./serial";

export function useBleState(): BleState {
  return useSyncExternalStore(
    (cb) => ble.state.on(cb),
    () => ble.current
  );
}

export function useSerialState(): SerialState {
  return useSyncExternalStore(
    (cb) => serial.onState(cb),
    () => serial.current
  );
}

/** Live USB-C log (throttled to one render per animation frame). */
export function useSerialLines(): [SerialLine[], () => void] {
  const [lines, setLines] = useState<SerialLine[]>(() => [...serial.history]);
  useEffect(() => {
    let frame = 0;
    const off = serial.onLine(() => {
      if (frame) return;
      frame = requestAnimationFrame(() => {
        frame = 0;
        setLines([...serial.history]);
      });
    });
    return () => {
      off();
      if (frame) cancelAnimationFrame(frame);
    };
  }, []);
  const clear = () => {
    serial.clearHistory();
    setLines([]);
  };
  return [lines, clear];
}
