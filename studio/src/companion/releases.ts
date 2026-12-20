import type { ReleaseChannel } from "../types";
import { compareSemver } from "./version";

// Written by scripts/fetch-firmware.mjs at deploy time; the files are served by the same static site.
export interface ReleaseAsset {
  file: string;
  size: number;
  sha256: string;
  /** GitHub download URL (used by the stick itself over Wi-Fi). */
  url: string;
  /** Same file on this site (used by the browser: GitHub downloads don't allow cross-site requests). */
  path: string;
}

export interface FirmwareRelease {
  tag: string;
  version: string;
  prerelease: boolean;
  published_at: string;
  html_url: string;
  ota: ReleaseAsset;
  full: ReleaseAsset;
}

export type RemoteChannel = Exclude<ReleaseChannel, "local">;

export async function loadReleases(): Promise<FirmwareRelease[]> {
  const r = await fetch("/firmware/releases.json", { cache: "no-cache" });
  if (!r.ok) throw new Error("Could not load the firmware list.");
  if (!r.headers.get("content-type")?.includes("json"))
    throw new Error("This build has no firmware list (it is added by `pnpm build`).");
  const data = (await r.json()) as { releases?: FirmwareRelease[] };
  return [...(data.releases || [])].sort((a, b) => compareSemver(b.version, a.version));
}

function channelOf(version: string): RemoteChannel {
  const pre = version.split("-", 2)[1]?.toLowerCase() ?? "";
  if (!pre) return "stable";
  return pre.includes("beta") || pre.includes("rc") ? "beta" : "alpha";
}

/** stable = releases only; beta = also beta/RC; alpha = everything. */
export function inChannel(release: FirmwareRelease, channel: RemoteChannel): boolean {
  const c = channelOf(release.version);
  if (channel === "alpha") return true;
  if (channel === "beta") return c !== "alpha";
  return c === "stable" && !release.prerelease;
}

export function latestFor(releases: FirmwareRelease[], channel: RemoteChannel): FirmwareRelease | null {
  return releases.find((r) => inChannel(r, channel)) ?? null;
}

const RANK: Record<RemoteChannel, number> = { stable: 0, beta: 1, alpha: 2 };

/** Same rule as the stick: newer in the channel, or the running build is from a less stable channel than the selected one. */
export function needsChange(latest: string, current: string, channel: RemoteChannel): boolean {
  const c = compareSemver(latest, current);
  return c > 0 || (c !== 0 && RANK[channelOf(current.replace(/^v/i, ""))] > RANK[channel]);
}

export function isRemoteChannel(v: unknown): v is RemoteChannel {
  return v === "stable" || v === "beta" || v === "alpha";
}

export async function downloadAsset(asset: ReleaseAsset): Promise<Uint8Array> {
  const r = await fetch(asset.path);
  if (!r.ok) throw new Error(`Could not download ${asset.file} (${r.status}).`);
  const data = new Uint8Array(await r.arrayBuffer());
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", data));
  const hex = Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("");
  if (asset.sha256 && hex !== asset.sha256.toLowerCase()) throw new Error(`${asset.file} is corrupted (checksum mismatch).`);
  return data;
}
