#!/usr/bin/env python3
"""Parse and extract files from a FAT12 logfs image."""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path


def parse_bpb(image_bytes: bytes) -> dict[str, int]:
    """Parse FAT12 BIOS Parameter Block from the boot sector."""
    if len(image_bytes) < 62:
        raise ValueError("Image is smaller than a valid FAT12 boot sector.")

    (
        bytes_per_sector,
        sectors_per_cluster,
        reserved_sectors,
        num_fats,
        root_entry_count,
        total_sectors_16,
        _media,
        sectors_per_fat,
        _sectors_per_track,
        _num_heads,
        _hidden_sectors,
        total_sectors_32,
    ) = struct.unpack_from("<HBHBHHBHHHII", image_bytes, 11)

    if bytes_per_sector == 0 or sectors_per_cluster == 0 or sectors_per_fat == 0:
        raise ValueError("Invalid FAT12 BPB geometry (zero sector/cluster/FAT size).")

    total_sectors = total_sectors_16 if total_sectors_16 != 0 else total_sectors_32
    fat_size = sectors_per_fat * bytes_per_sector
    fat_offset = reserved_sectors * bytes_per_sector
    root_dir_offset = fat_offset + num_fats * fat_size
    root_dir_size = root_entry_count * 32
    data_offset = root_dir_offset + root_dir_size
    cluster_size = bytes_per_sector * sectors_per_cluster

    return {
        "bytes_per_sector": bytes_per_sector,
        "sectors_per_cluster": sectors_per_cluster,
        "reserved_sectors": reserved_sectors,
        "num_fats": num_fats,
        "root_entry_count": root_entry_count,
        "total_sectors": total_sectors,
        "sectors_per_fat": sectors_per_fat,
        "fat_size": fat_size,
        "fat_offset": fat_offset,
        "root_dir_offset": root_dir_offset,
        "root_dir_size": root_dir_size,
        "data_offset": data_offset,
        "cluster_size": cluster_size,
    }


def get_fat12_entry(fat_data: bytes, cluster: int) -> int:
    """Read a 12-bit FAT entry for the given cluster."""
    offset = cluster + (cluster // 2)
    if offset + 2 > len(fat_data):
        return 0xFFF
    val = int.from_bytes(fat_data[offset : offset + 2], "little")
    return (val & 0x0FFF) if (cluster % 2 == 0) else (val >> 4)


def read_cluster_chain(
    image_bytes: bytes,
    fat_data: bytes,
    bpb: dict[str, int],
    start_cluster: int,
) -> bytes:
    """Follow a FAT12 cluster chain and return its concatenated data."""
    if start_cluster < 2:
        return b""

    chunks: list[bytes] = []
    visited: set[int] = set()
    cluster = start_cluster
    cluster_size = bpb["cluster_size"]
    data_offset = bpb["data_offset"]

    while 2 <= cluster < 0xFF0:
        if cluster in visited:
            break
        visited.add(cluster)

        offset = data_offset + (cluster - 2) * cluster_size
        if offset >= len(image_bytes):
            break
        chunks.append(image_bytes[offset : offset + cluster_size])
        cluster = get_fat12_entry(fat_data, cluster)

    return b"".join(chunks)


def decode_lfn_part(entry: bytes) -> str:
    """Decode UTF-16LE characters from a single VFAT LFN directory entry."""
    raw = entry[1:11] + entry[14:26] + entry[28:32]
    chars: list[str] = []
    for i in range(0, len(raw), 2):
        code = int.from_bytes(raw[i : i + 2], "little")
        if code in (0x0000, 0xFFFF):
            break
        chars.append(chr(code))
    return "".join(chars)


def decode_short_name(entry: bytes) -> str:
    """Decode an 8.3 short filename, honoring NT case flags."""
    nt_res = entry[12]
    base = entry[0:8].decode("ascii", errors="replace").rstrip(" ")
    ext = entry[8:11].decode("ascii", errors="replace").rstrip(" ")

    if nt_res & 0x08:
        base = base.lower()
    if nt_res & 0x10:
        ext = ext.lower()

    return f"{base}.{ext}" if ext else base


def sanitize_name(name: str) -> str:
    """Sanitize a filename component for safe local filesystem extraction."""
    cleaned = name.replace("/", "_").replace("\\", "_").strip("\x00")
    if cleaned in ("", ".", ".."):
        return "_unnamed"
    return cleaned


def extract_directory(
    dir_bytes: bytes,
    out_dir: Path,
    image_bytes: bytes,
    fat_data: bytes,
    bpb: dict[str, int],
    rel_prefix: str = "",
) -> int:
    """Recursively extract files and subdirectories from raw directory bytes."""
    out_dir.mkdir(parents=True, exist_ok=True)
    lfn_parts: dict[int, str] = {}
    extracted_count = 0

    for offset in range(0, len(dir_bytes), 32):
        entry = dir_bytes[offset : offset + 32]
        if len(entry) < 32:
            break

        first_byte = entry[0]
        if first_byte == 0x00:
            break
        if first_byte == 0xE5:
            lfn_parts.clear()
            continue

        attr = entry[11]
        if attr == 0x0F:
            seq = first_byte & 0x1F
            if first_byte & 0x40:
                lfn_parts.clear()
            lfn_parts[seq] = decode_lfn_part(entry)
            continue

        if attr & 0x08:
            lfn_parts.clear()
            continue

        if lfn_parts:
            name = "".join(lfn_parts[k] for k in sorted(lfn_parts))
            lfn_parts.clear()
        else:
            name = decode_short_name(entry)

        if name in (".", ".."):
            continue

        safe_name = sanitize_name(name)
        first_cluster = int.from_bytes(entry[26:28], "little")
        file_size = int.from_bytes(entry[28:32], "little")
        rel_path = f"{rel_prefix}/{safe_name}" if rel_prefix else safe_name
        target_path = out_dir / safe_name

        if attr & 0x10:
            sub_bytes = read_cluster_chain(image_bytes, fat_data, bpb, first_cluster)
            extracted_count += extract_directory(
                sub_bytes,
                target_path,
                image_bytes,
                fat_data,
                bpb,
                rel_path,
            )
        else:
            data = read_cluster_chain(image_bytes, fat_data, bpb, first_cluster)[:file_size]
            target_path.write_bytes(data)
            print(f"{rel_path} ({len(data)} bytes)")
            extracted_count += 1

    return extracted_count


def extract_logfs(image_path: Path, output_dir: Path) -> int:
    """Parse a FAT12 logfs image and extract its contents to output_dir."""
    image_bytes = image_path.read_bytes()
    bpb = parse_bpb(image_bytes)
    fat_data = image_bytes[bpb["fat_offset"] : bpb["fat_offset"] + bpb["fat_size"]]
    root_bytes = image_bytes[
        bpb["root_dir_offset"] : bpb["root_dir_offset"] + bpb["root_dir_size"]
    ]

    return extract_directory(root_bytes, output_dir, image_bytes, fat_data, bpb)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Parse and extract files from a FAT12 logfs image."
    )
    parser.add_argument(
        "image",
        nargs="?",
        default="logfs.img",
        help="Path to the FAT12 logfs image (default: logfs.img)",
    )
    parser.add_argument(
        "-o",
        "--output",
        default="logfs_out",
        help="Output directory for extracted files (default: logfs_out)",
    )
    args = parser.parse_args()

    image_path = Path(args.image)
    if not image_path.is_file():
        print(f"Error: input image not found: {image_path}", file=sys.stderr)
        return 1

    output_dir = Path(args.output)
    count = extract_logfs(image_path, output_dir)
    print(f"Extracted {count} file(s) to {output_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
