import compat from "./compat.json";

/** `vite --mode web` / `pnpm build`: the hosted Companion. Everything else is local development with the Python server. */
export const IS_WEB = import.meta.env.MODE === "web";

export const COMPANION_VERSION = compat.companion_version;
export const MIN_FW_VERSION = compat.min_fw;
export const MAX_FW_VERSION = compat.max_fw;

export const LOCAL_ONLY_HINT = "Only available in local development";

export function bluetoothSupported(): boolean {
  return typeof navigator !== "undefined" && "bluetooth" in navigator;
}

export function serialSupported(): boolean {
  return typeof navigator !== "undefined" && "serial" in navigator;
}
