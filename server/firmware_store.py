"""Firmware catalog, downloader and local storage for M5StickS3 (USB-C flashing happens in the browser)."""

from __future__ import annotations

import asyncio
import json
import os
import re
import time
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Callable, Optional

import httpx

ROOT_DIR = Path(__file__).resolve().parent.parent
_ENV_DATA_DIR = os.environ.get("MATOS_DATA_DIR")
DATA_DIR = Path(_ENV_DATA_DIR).expanduser() if _ENV_DATA_DIR else ROOT_DIR
DATA_DIR.mkdir(parents=True, exist_ok=True)
FIRMWARES_DIR = DATA_DIR / "firmwares"
FIRMWARES_DIR.mkdir(parents=True, exist_ok=True)


@dataclass
class CatalogEntry:
    id: str
    name: str
    description: str
    repo: str
    asset_pattern: str
    category: str
    homepage: str
    default_rotation: int = 0  # UI casing rotation hint in degrees (0 or 90/270)


CATALOG: list[CatalogEntry] = [
    CatalogEntry(
        id="m5launcher-sticks3",
        name="M5Launcher (StickS3)",
        description="Popular multi-firmware bootloader & OTA launcher by bmorcelli for the M5StickS3.",
        repo="bmorcelli/Launcher",
        asset_pattern=r"Launcher-m5stack-sticks3\.bin$",
        category="Bootloader / OTA",
        homepage="https://github.com/bmorcelli/Launcher",
        default_rotation=270,
    ),
    CatalogEntry(
        id="bruce-sticks3",
        name="Bruce Firmware (StickS3)",
        description="Community firmware for M5StickS3 (USB flash ready; note: M5GFX autodetect shows no display in esp-emu v1.5.0 yet).",
        repo="BruceDevices/firmware",
        asset_pattern=r"Bruce-m5stack-sticks3\.bin$",
        category="Community (USB-Flash)",
        homepage="https://github.com/BruceDevices/firmware",
        default_rotation=270,
    ),
]

# Short-lived cache for GitHub latest release tags (avoids rate-limit spam)
_REMOTE_TAG_CACHE: dict[str, tuple[float, Optional[str]]] = {}
_REMOTE_TAG_TTL = 600.0


async def _get_latest_remote_tag(repo: str) -> Optional[str]:
    now = time.monotonic()
    cached = _REMOTE_TAG_CACHE.get(repo)
    if cached and (now - cached[0]) < _REMOTE_TAG_TTL:
        return cached[1]
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "MatOS-Studio/0.2",
    }
    try:
        async with httpx.AsyncClient(follow_redirects=True, timeout=6.0) as client:
            r = await client.get(f"https://api.github.com/repos/{repo}/releases/latest", headers=headers)
            if r.status_code == 200:
                tag = r.json().get("tag_name")
                _REMOTE_TAG_CACHE[repo] = (now, tag)
                return tag
    except Exception:
        pass
    return cached[1] if cached else None


def _norm_ver(v: Optional[str]) -> str:
    return (v or "").strip().lstrip("vV")


def inspect_firmware_bin(path: Path) -> dict:
    """Inspect an ESP32-S3 binary to check if it's a merged flash image."""
    size = path.stat().st_size
    info = {
        "filename": path.name,
        "path": str(path),
        "size": size,
        "size_mb": round(size / (1024 * 1024), 2),
        "modified": path.stat().st_mtime,
        "is_merged_flash": False,
        "has_partition_table": False,
        "chip_hint": "esp32s3",
        "elf_path": None,
    }
    elf_candidate = path.with_suffix(".elf")
    if elf_candidate.exists():
        info["elf_path"] = str(elf_candidate)

    try:
        with path.open("rb") as f:
            head = f.read(32)
            if len(head) >= 1 and head[0] == 0xE9:
                info["is_merged_flash"] = True
            if size >= 0x8020:
                f.seek(0x8000)
                pt = f.read(2)
                if pt == b"\xAA\x50":
                    info["has_partition_table"] = True
    except OSError:
        pass

    meta_path = path.with_suffix(".meta.json")
    if meta_path.exists():
        try:
            meta = json.loads(meta_path.read_text())
            info["meta"] = meta
        except Exception:
            pass
    return info


def list_local_firmwares() -> list[dict]:
    items = []
    for p in sorted(FIRMWARES_DIR.glob("*.bin"), key=lambda x: x.stat().st_mtime, reverse=True):
        if p.name.endswith("-ota.bin"):
            continue
        items.append(inspect_firmware_bin(p))
    return items


def resolve_firmware_path(filename: str) -> Path:
    safe = Path(filename).name
    p = FIRMWARES_DIR / safe
    if not p.exists():
        raise FileNotFoundError(f"Firmware not found: {safe}")
    return p


async def get_unified_firmwares() -> list[dict]:
    """Return one unified list merging own projects, catalog firmwares, and custom local .bin files."""
    locals_list = list_local_firmwares()
    used_files: set[str] = set()
    unified: list[dict] = []

    # 1. Own OS Project: MatOS
    matos_versions = [f for f in locals_list if f["filename"].startswith("MatOS-")]
    for f in matos_versions:
        used_files.add(f["filename"])
    unified.append({
        "id": "matos",
        "kind": "project",
        "name": "MatOS",
        "description": "Your own ESP-IDF operating system for the M5StickS3 with ST7789, BMI270 IMU, M5PM1, push-to-talk mic (BLE & Wi-Fi) and OTA.",
        "category": "Own OS",
        "homepage": None,
        "repo": None,
        "default_rotation": 0,
        "installed": len(matos_versions) > 0,
        "versions": matos_versions,
    })

    # 2. Catalog firmwares (each groups all matching local installed versions + checks latest GitHub tag)
    remote_tags = await asyncio.gather(*(_get_latest_remote_tag(e.repo) for e in CATALOG))
    for entry, latest_remote in zip(CATALOG, remote_tags):
        pat = re.compile(entry.asset_pattern, re.IGNORECASE)
        matched = [
            f for f in locals_list
            if f["filename"] not in used_files
            and (
                (f.get("meta") or {}).get("catalog_id") == entry.id
                or pat.search(f["filename"])
            )
        ]
        for f in matched:
            used_files.add(f["filename"])

        installed_versions = [
            _norm_ver((f.get("meta") or {}).get("version")) for f in matched if (f.get("meta") or {}).get("version")
        ]
        latest_installed = (matched[0].get("meta") or {}).get("version") if matched else None
        update_available = bool(
            matched
            and latest_remote
            and _norm_ver(latest_remote) not in installed_versions
        )

        unified.append({
            "id": entry.id,
            "kind": "catalog",
            "name": entry.name,
            "description": entry.description,
            "category": entry.category,
            "homepage": entry.homepage,
            "repo": entry.repo,
            "default_rotation": entry.default_rotation,
            "installed": len(matched) > 0,
            "installed_version": latest_installed,
            "latest_remote_version": latest_remote,
            "update_available": update_available,
            "versions": matched,
        })

    # 3. Any remaining custom / uploaded / URL-downloaded firmwares
    for f in locals_list:
        if f["filename"] in used_files:
            continue
        meta = f.get("meta") or {}
        unified.append({
            "id": f"custom:{f['filename']}",
            "kind": "custom",
            "name": meta.get("name") or f["filename"].removesuffix(".bin"),
            "description": meta.get("source_url") or "Locally imported ESP32-S3 firmware binary.",
            "category": "Custom Binary",
            "homepage": meta.get("source_url"),
            "repo": None,
            "default_rotation": meta.get("default_rotation", 0),
            "installed": True,
            "versions": [f],
        })

    return unified


async def get_catalog_with_status() -> list[dict]:
    local_files = {p.name: p for p in FIRMWARES_DIR.glob("*.bin")}
    out = []
    for entry in CATALOG:
        d = asdict(entry)
        pat = re.compile(entry.asset_pattern, re.IGNORECASE)
        matched = next((name for name in local_files if pat.search(name)), None)
        d["installed"] = matched is not None
        d["local_filename"] = matched
        out.append(d)
    return out


async def download_catalog_firmware(
    catalog_id: str,
    on_progress: Optional[Callable[[dict], None]] = None,
) -> dict:
    entry = next((c for c in CATALOG if c.id == catalog_id), None)
    if entry is None:
        raise ValueError(f"Unknown catalog id: {catalog_id}")

    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "MatOS-Studio/0.1",
    }
    async with httpx.AsyncClient(follow_redirects=True, timeout=60.0) as client:
        rel_url = f"https://api.github.com/repos/{entry.repo}/releases/latest"
        resp = await client.get(rel_url, headers=headers)
        resp.raise_for_status()
        release = resp.json()

        pat = re.compile(entry.asset_pattern, re.IGNORECASE)
        asset = next((a for a in release.get("assets", []) if pat.search(a["name"])), None)
        if asset is None:
            raise FileNotFoundError(
                f"No matching M5StickS3 asset in {entry.repo} release {release.get('tag_name')}"
            )

        download_url = asset["browser_download_url"]
        filename = Path(asset["name"]).name
        dest = FIRMWARES_DIR / filename
        tmp = dest.with_suffix(".bin.part")

        total = int(asset.get("size") or 0)
        received = 0
        async with client.stream("GET", download_url, headers={"User-Agent": "MatOS-Studio/0.1"}) as dl:
            dl.raise_for_status()
            if not total:
                total = int(dl.headers.get("content-length") or 0)
            with tmp.open("wb") as f:
                async for chunk in dl.aiter_bytes(65536):
                    f.write(chunk)
                    received += len(chunk)
                    if on_progress:
                        on_progress({
                            "catalog_id": catalog_id,
                            "filename": filename,
                            "received": received,
                            "total": total,
                            "percent": round((received / total) * 100, 1) if total else 0,
                        })

        tmp.replace(dest)
        meta = {
            "catalog_id": entry.id,
            "name": entry.name,
            "version": release.get("tag_name"),
            "source_url": download_url,
            "default_rotation": entry.default_rotation,
            "downloaded_at": time.time(),
        }
        dest.with_suffix(".meta.json").write_text(json.dumps(meta, indent=2))
        return inspect_firmware_bin(dest)


async def download_url_firmware(url: str, filename: Optional[str] = None) -> dict:
    if not filename:
        raw_name = url.rstrip("/").split("/")[-1].split("?")[0]
        filename = raw_name if raw_name.endswith(".bin") else f"{raw_name or 'firmware'}.bin"
    safe = re.sub(r"[^a-zA-Z0-9._-]", "_", Path(filename).name)
    if not safe.endswith(".bin"):
        safe += ".bin"

    dest = FIRMWARES_DIR / safe
    tmp = dest.with_suffix(".bin.part")
    async with httpx.AsyncClient(follow_redirects=True, timeout=60.0) as client:
        async with client.stream("GET", url, headers={"User-Agent": "MatOS-Studio/0.1"}) as dl:
            dl.raise_for_status()
            with tmp.open("wb") as f:
                async for chunk in dl.aiter_bytes(65536):
                    f.write(chunk)
    tmp.replace(dest)
    dest.with_suffix(".meta.json").write_text(
        json.dumps({"source_url": url, "downloaded_at": time.time()}, indent=2)
    )
    return inspect_firmware_bin(dest)
