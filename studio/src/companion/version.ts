import compat from "./compat.json";

export function normVer(v?: string | null): string {
  return (v || "").trim().replace(/^v/i, "");
}

function semverTuple(v?: string | null): [number, number, number, number, number] {
  const s = normVer(v);
  if (!s) return [0, 0, 0, 0, 0];
  const [core, preRaw] = s.split("-", 2);
  const nums = (core.match(/\d+/g) || []).map((x) => parseInt(x, 10));
  while (nums.length < 3) nums.push(0);
  if (!preRaw) return [nums[0], nums[1], nums[2], 4, 0];
  const pre = preRaw.toLowerCase();
  const rank =
    pre.includes("nightly") || pre.includes("dev")
      ? 0
      : pre.includes("alpha")
      ? 1
      : pre.includes("beta")
      ? 2
      : pre.includes("rc")
      ? 3
      : 1;
  const preNums = (pre.match(/\d+/g) || []).map((x) => parseInt(x, 10));
  return [nums[0], nums[1], nums[2], rank, preNums[0] ?? 0];
}

/** SemVer incl. pre-releases: 0.10.25-alpha1 < 0.10.25-beta1 < 0.10.25. */
export function compareSemver(a?: string | null, b?: string | null): number {
  const ta = semverTuple(a);
  const tb = semverTuple(b);
  for (let i = 0; i < 5; i++) {
    if (ta[i] !== tb[i]) return ta[i] < tb[i] ? -1 : 1;
  }
  return 0;
}

export type CompatStatus = "compatible" | "too_old" | "too_new" | "no_firmware";

export interface CompatibilityResult {
  compatible: boolean;
  status: CompatStatus;
  deviceVersion: string;
  companionVersion: string;
  minCompat: string;
  maxCompat: string;
}

/** Which stick firmware versions this Companion can talk to (studio/src/companion/compat.json). */
export function evaluateCompatibility(deviceVersion?: string | null): CompatibilityResult {
  const base = {
    deviceVersion: normVer(deviceVersion),
    companionVersion: compat.companion_version,
    minCompat: compat.min_fw,
    maxCompat: compat.max_fw,
  };
  if (!base.deviceVersion) return { ...base, compatible: false, status: "no_firmware" };
  if (compareSemver(base.deviceVersion, compat.min_fw) < 0) return { ...base, compatible: false, status: "too_old" };
  if (compat.max_fw && compareSemver(base.deviceVersion, compat.max_fw) > 0)
    return { ...base, compatible: false, status: "too_new" };
  return { ...base, compatible: true, status: "compatible" };
}
