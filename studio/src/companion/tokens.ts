// Pairing tokens per stick ("MatOS-1A2B" -> 24 hex chars). The stick only accepts wireless changes carrying its token.
const KEY = "matos.pairTokens";

function load(): Record<string, string> {
  try {
    const raw = localStorage.getItem(KEY);
    return raw ? (JSON.parse(raw) as Record<string, string>) : {};
  } catch {
    return {};
  }
}

function save(tokens: Record<string, string>) {
  localStorage.setItem(KEY, JSON.stringify(tokens));
}

export function getToken(deviceId: string): string | null {
  return load()[deviceId] ?? null;
}

export function allTokens(): Record<string, string> {
  return load();
}

export function setToken(deviceId: string, token: string) {
  save({ ...load(), [deviceId]: token });
}

export function removeToken(deviceId: string) {
  const t = load();
  delete t[deviceId];
  save(t);
}

export function newToken(): string {
  const bytes = crypto.getRandomValues(new Uint8Array(12));
  return Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
}
