#!/usr/bin/env python3
"""Generate update.json for KernelSU updateJson and PABL-FB WebUI."""

import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VERSION_RE = re.compile(r"^v[0-9]+\.[0-9]+\.[0-9]+(-(rc[0-9]+|dev|beta))?$")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def read_version_name(repo_root: Path) -> str:
    ver_file = repo_root / "VERSION"
    if not ver_file.is_file():
        raise SystemExit(f"ERROR: Missing VERSION file at {ver_file}")
    ver = ver_file.read_text(encoding="utf-8").strip()
    if not VERSION_RE.match(ver):
        raise SystemExit(f"ERROR: Invalid VERSION '{ver}' (expected vx.y.z[-rc1|-rc2|-dev|-beta])")
    return ver


def read_commit_count(repo_root: Path) -> int:
    shallow = subprocess.check_output(
        ["git", "-C", str(repo_root), "-c", f"safe.directory={repo_root}", "rev-parse", "--is-shallow-repository"],
        text=True,
    ).strip()
    if shallow == "true":
        raise SystemExit("ERROR: Shallow git clone detected; fetch-depth=0 is required for versionCode.")
    out = subprocess.check_output(
        ["git", "-C", str(repo_root), "-c", f"safe.directory={repo_root}", "rev-list", "--count", "HEAD"],
        text=True,
    ).strip()
    val = int(out)
    if val <= 0:
        raise SystemExit(f"ERROR: Invalid commit count {val}")
    return val


def main() -> None:
    parser = argparse.ArgumentParser(description="Generate update.json manifest")
    parser.add_argument("--pabl-img", required=True, help="Path to built PABL-FB v4 .img")
    parser.add_argument("--out", required=True, help="Output update.json path")
    parser.add_argument("--repo", default="WASDDestroy/tb522fu-edk2-bootloader", help="GitHub owner/repo")
    parser.add_argument("--tag", default="", help="Optional release tag (defaults to latest/download)")
    parser.add_argument("--pabl-img-name", default="", help="Asset filename for PABL-FB image")
    parser.add_argument("--module-zip-name", default="pabl_ota_bridge.zip", help="Asset filename for module zip")
    parser.add_argument("--version", default="", help="Override version string")
    parser.add_argument("--version-code", type=int, default=0, help="Override integer versionCode")
    args = parser.parse_args()

    pabl_img = Path(args.pabl_img)
    if not pabl_img.is_file():
        raise SystemExit(f"ERROR: PABL-FB image not found: {pabl_img}")

    ver_name = args.version.strip() or read_version_name(ROOT)
    if not VERSION_RE.match(ver_name):
        raise SystemExit(f"ERROR: Invalid --version '{ver_name}'")
    ver_code = args.version_code if args.version_code > 0 else read_commit_count(ROOT)
    pabl_sha = sha256_file(pabl_img)

    pabl_asset = args.pabl_img_name.strip() or pabl_img.name
    if args.tag.strip():
        base_dl = f"https://github.com/{args.repo}/releases/download/{args.tag.strip()}"
        pabl_changelog = f"https://github.com/{args.repo}/releases/tag/{args.tag.strip()}"
    else:
        base_dl = f"https://github.com/{args.repo}/releases/latest/download"
        pabl_changelog = f"https://github.com/{args.repo}/releases"

    manifest = {
        "version": ver_name,
        "versionCode": ver_code,
        "zipUrl": f"{base_dl}/{args.module_zip_name}",
        "changelog": f"https://raw.githubusercontent.com/{args.repo}/main/README.md",
        "pabl_fb": {
            "version": ver_name,
            "versionCode": ver_code,
            "imgUrl": f"{base_dl}/{pabl_asset}",
            "sha256": pabl_sha,
            "changelog": pabl_changelog,
        },
    }

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    print(f"Generated {out_path} ({ver_name} #{ver_code}, sha256={pabl_sha})")


if __name__ == "__main__":
    main()
