// Copies the newest MatOS GitHub releases into the Companion's static assets (dist/companion/firmware/).
// GitHub release downloads send no CORS headers, so the browser can only load firmware served from our own origin.
import { createHash } from "node:crypto";
import { mkdir, rm, writeFile } from "node:fs/promises";
import path from "node:path";

const REPO = process.env.GITHUB_REPOSITORY || "matthias-hausberger/matOS";
const KEEP = 10;
const OUT_DIR = path.resolve(import.meta.dirname, "..", "dist", "companion", "firmware");
const FILES = { ota: "MatOS-m5sticks3-ota.bin", full: "MatOS-m5sticks3.bin" };

const apiHeaders = {
  Accept: "application/vnd.github+json",
  "User-Agent": "matos-companion-build",
  ...(process.env.GITHUB_TOKEN ? { Authorization: `Bearer ${process.env.GITHUB_TOKEN}` } : {}),
};

async function download(asset) {
  // The API asset URL with Accept: octet-stream works for public and private repos (redirects to the file host).
  const res = await fetch(asset.url, { headers: { ...apiHeaders, Accept: "application/octet-stream" } });
  if (!res.ok) throw new Error(`Download ${asset.name} -> HTTP ${res.status}`);
  return Buffer.from(await res.arrayBuffer());
}

function sha256(buf) {
  return createHash("sha256").update(buf).digest("hex");
}

async function main() {
  const all = [];
  for (let page = 1; page <= 5; page++) {
    const url = `https://api.github.com/repos/${REPO}/releases?per_page=100&page=${page}`;
    const res = await fetch(url, { headers: apiHeaders });
    if (res.status === 404 && !process.env.GITHUB_TOKEN) {
      // Local build without a token while the repo is not public: ship the app without firmware files.
      console.warn(`firmware: ${REPO} is not readable without GITHUB_TOKEN — skipping release files`);
      break;
    }
    if (!res.ok) throw new Error(`GET ${url} -> HTTP ${res.status}`);
    const batch = await res.json();
    all.push(...batch);
    if (batch.length < 100) break;
  }

  const sorted = all
    .filter((r) => !r.draft)
    .map((r) => ({ release: r, assets: Object.fromEntries(r.assets.map((a) => [a.name, a])) }))
    .filter(({ assets }) => assets["manifest.json"] && assets[FILES.ota] && assets[FILES.full])
    .sort((a, b) => Date.parse(b.release.published_at) - Date.parse(a.release.published_at));
  const usable = sorted.slice(0, KEEP);
  // Many alpha builds must not push the newest stable or beta release out of the list
  for (const wanted of [(r) => !r.prerelease, (r) => /beta|rc/i.test(r.tag_name)]) {
    const newest = sorted.find(({ release }) => wanted(release));
    if (newest && !usable.includes(newest)) usable.push(newest);
  }

  await rm(OUT_DIR, { recursive: true, force: true });
  await mkdir(OUT_DIR, { recursive: true });

  const releases = [];
  for (const { release, assets } of usable) {
    const tag = release.tag_name;
    const manifest = JSON.parse((await download(assets["manifest.json"])).toString("utf8"));
    const dir = path.join(OUT_DIR, tag);
    await mkdir(dir, { recursive: true });
    await writeFile(path.join(dir, "manifest.json"), JSON.stringify(manifest, null, 2));

    const entry = {
      tag,
      version: manifest.version,
      prerelease: Boolean(release.prerelease),
      published_at: release.published_at,
      html_url: release.html_url,
    };
    for (const kind of ["ota", "full"]) {
      const want = manifest[kind];
      if (!want || want.file !== FILES[kind]) {
        throw new Error(`${tag}: manifest.json has no "${kind}" entry for ${FILES[kind]}`);
      }
      const data = await download(assets[want.file]);
      const digest = sha256(data);
      if (data.length !== want.size || digest !== want.sha256) {
        throw new Error(
          `${tag}/${want.file}: checksum mismatch (got ${data.length} B sha256 ${digest}, ` +
            `manifest says ${want.size} B sha256 ${want.sha256})`,
        );
      }
      await writeFile(path.join(dir, want.file), data);
      entry[kind] = {
        file: want.file,
        size: want.size,
        sha256: want.sha256,
        url: want.url,
        path: `/firmware/${tag}/${want.file}`,
      };
    }
    releases.push(entry);
    console.log(`firmware: ${tag} (${entry.full.size} + ${entry.ota.size} bytes)`);
  }

  const index = { repo: REPO, generated_at: new Date().toISOString(), releases };
  await writeFile(path.join(OUT_DIR, "releases.json"), JSON.stringify(index, null, 2));
  console.log(`firmware: wrote releases.json with ${releases.length} release(s) from ${REPO}`);
}

main().catch((err) => {
  console.error(`fetch-firmware failed: ${err.message}`);
  process.exit(1);
});
