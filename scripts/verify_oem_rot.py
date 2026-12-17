#!/usr/bin/env python3
"""
End-to-end verification suite for PABL-FB OEM KeyMint RoT unification.

Supports two live verification modes (and auto-detection):
  1. fastboot mode: queries `oem-rot-*` getvars and runs `fastboot oem verify-oem-rot`.
  2. adb mode:      checks Android verified boot props, extracts AVB0 PublicKey from
                    live `vbmeta_system<slot>`, parses FAT12 `logfs` (`FBLOG*.TXT`) to
                    verify `PkSrc`, `PkSha256`, `RotSha256`, `KeyMasterSetRotAndBootState`,
                    and `SetVerifiedBootHash+SPU`, and decodes CBOR KMKD tags in
                    `/metadata/vold/metadata_encryption/key/keymaster_key_blob`.
"""

import argparse
import hashlib
import re
import struct
import subprocess
import sys
from pathlib import Path
from typing import Any, Optional


MAX_OEM_PK_SIZE = 2048

KM_TAG_NAMES = {
    0x10000001: "PURPOSE",
    0x20000001: "PURPOSE",
    0x10000002: "ALGORITHM",
    0x30000003: "KEY_SIZE",
    0x20000004: "BLOCK_MODE",
    0x20000006: "PADDING",
    0x30000008: "MIN_MAC_LENGTH",
    0x7000012F: "NO_AUTH_REQUIRED",
    0x700001F7: "ROLLBACK_RESISTANCE",
    0x100002BD: "ORIGIN",
    0x600002BD: "CREATION_DATETIME",
    0x100002BE: "BLOB_USAGE_REQUIREMENTS",
    0x300002C1: "OS_VERSION",
    0x300002C2: "OS_PATCHLEVEL",
    0x300002CE: "VENDOR_PATCHLEVEL",
    0x300002CF: "BOOT_PATCHLEVEL",
}


def redact_sensitive(text: str) -> str:
    text = re.sub(r"(serialno=)[^\s,;]+", r"\1<REDACTED>", text)
    text = re.sub(
        r"(GSN|PSN|BL_UNLOCK_SN1|BL_UNLOCK_SN2|serialno)\s*[:=]\s*[A-Za-z0-9_-]+",
        r"\1:<REDACTED>",
        text,
        flags=re.IGNORECASE,
    )
    return text


def run_cmd(cmd: list[str], binary: bool = False) -> subprocess.CompletedProcess:
    return subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=not binary,
        check=False,
    )


def build_adb_cmd(serial: Optional[str], *args: str) -> list[str]:
    cmd = ["adb"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend(args)
    return cmd


def build_fastboot_cmd(serial: Optional[str], *args: str) -> list[str]:
    cmd = ["fastboot"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend(args)
    return cmd


def extract_avb0_from_image(blob: bytes) -> bytes:
    if len(blob) >= 256 and blob[:4] == b"AVB0":
        return blob
    if len(blob) >= 64 and blob[-64:-60] == b"AVBf":
        vb_off, vb_sz = struct.unpack_from(">QQ", blob, len(blob) - 64 + 20)
        if vb_off + vb_sz <= len(blob) and blob[vb_off : vb_off + 4] == b"AVB0":
            return blob[vb_off : vb_off + vb_sz]
    raise ValueError("Input does not start with AVB0 and has no valid trailing AVBf footer")


def extract_avb0_public_key_and_hashes(blob: bytes) -> dict[str, Any]:
    vbm = extract_avb0_from_image(blob)
    if len(vbm) < 256 or vbm[:4] != b"AVB0":
        raise ValueError("Invalid AVB0 header")
    auth_sz, aux_sz = struct.unpack_from(">QQ", vbm, 12)
    pk_off, pk_sz = struct.unpack_from(">QQ", vbm, 64)
    aux_start = 256 + auth_sz
    if (
        auth_sz > len(vbm) - 256
        or aux_start > len(vbm)
        or aux_sz > len(vbm) - aux_start
        or pk_off > aux_sz
        or pk_sz > aux_sz - pk_off
        or pk_sz == 0
        or pk_sz > MAX_OEM_PK_SIZE
    ):
        raise ValueError(f"AVB0 public key out of bounds (pk_off={pk_off}, pk_sz={pk_sz})")
    pk = vbm[aux_start + pk_off : aux_start + pk_off + pk_sz]
    pk_sha256 = hashlib.sha256(pk).hexdigest()
    rot_sha256 = hashlib.sha256(pk + b"\x00").hexdigest()
    return {
        "pk": pk,
        "pk_len": pk_sz,
        "pk_sha256": pk_sha256,
        "rot_sha256": rot_sha256,
    }


def unpack_fat_files(img: bytes) -> dict[str, bytes]:
    if len(img) < 512:
        raise ValueError("FAT image too small")
    bps, spc, rsv, nfats, rde, tot16, _media, spf = struct.unpack_from("<HBHBHHBH", img, 11)
    tot32, spf32 = struct.unpack_from("<II", img, 32)
    total_sectors = tot16 if tot16 != 0 else tot32
    sectors_per_fat = spf if spf != 0 else spf32
    if bps == 0 or spc == 0:
        raise ValueError("Invalid FAT BPB")

    fat_off = rsv * bps
    root_off = fat_off + nfats * sectors_per_fat * bps
    root_sz = rde * 32
    data_off = root_off + root_sz
    data_sectors = total_sectors - (rsv + nfats * sectors_per_fat + (root_sz + bps - 1) // bps)
    total_clusters = data_sectors // spc
    if total_clusters < 4085:
        bits = 12
        eoc = 0xFF8
    elif total_clusters < 65525:
        bits = 16
        eoc = 0xFFF8
    else:
        raise ValueError("FAT32 not supported for logfs")

    def next_clus(c: int) -> int:
        if bits == 12:
            o = fat_off + (c * 3) // 2
            val = struct.unpack_from("<H", img, o)[0]
            return (val >> 4) if (c & 1) else (val & 0xFFF)
        o = fat_off + c * 2
        return struct.unpack_from("<H", img, o)[0]

    def read_chain(c: int, size: Optional[int] = None) -> bytes:
        out = bytearray()
        seen = set()
        while 2 <= c < eoc and c not in seen:
            seen.add(c)
            off = data_off + (c - 2) * spc * bps
            out.extend(img[off : off + spc * bps])
            c = next_clus(c)
        return bytes(out[:size]) if size is not None else bytes(out)

    def walk_dir(buf: bytes, prefix: str = "") -> dict[str, bytes]:
        res: dict[str, bytes] = {}
        for off in range(0, len(buf), 32):
            ent = buf[off : off + 32]
            if len(ent) < 32 or ent[0] == 0x00:
                break
            if ent[0] == 0xE5 or ent[11] == 0x0F:
                continue
            name = ent[0:8].decode("ascii", "ignore").strip()
            ext = ent[8:11].decode("ascii", "ignore").strip()
            fn = f"{name}.{ext}" if ext else name
            if fn in (".", "..", ""):
                continue
            attr = ent[11]
            clus = struct.unpack_from("<H", ent, 26)[0]
            sz = struct.unpack_from("<I", ent, 28)[0]
            path = f"{prefix}{fn}"
            if attr & 0x10:
                res.update(walk_dir(read_chain(clus), path + "/"))
            else:
                res[path.upper()] = read_chain(clus, sz)
        return res

    return walk_dir(img[root_off : root_off + root_sz])


def decode_cbor(buf: bytes, pos: int = 0) -> tuple[Any, int]:
    if pos >= len(buf):
        raise ValueError("Unexpected end of CBOR data")
    ib = buf[pos]
    pos += 1
    major = (ib >> 5) & 0x7
    ai = ib & 0x1F

    def read_uint(a: int, p: int) -> tuple[int, int]:
        if a < 24:
            return a, p
        if a == 24:
            return buf[p], p + 1
        if a == 25:
            return struct.unpack_from(">H", buf, p)[0], p + 2
        if a == 26:
            return struct.unpack_from(">I", buf, p)[0], p + 4
        if a == 27:
            return struct.unpack_from(">Q", buf, p)[0], p + 8
        raise ValueError(f"Unsupported CBOR additional info {a}")

    if major == 0:
        val, pos = read_uint(ai, pos)
        return val, pos
    if major == 1:
        val, pos = read_uint(ai, pos)
        return -1 - val, pos
    if major == 2:
        ln, pos = read_uint(ai, pos)
        return buf[pos : pos + ln], pos + ln
    if major == 3:
        ln, pos = read_uint(ai, pos)
        return buf[pos : pos + ln].decode("utf-8", "replace"), pos + ln
    if major == 4:
        ln, pos = read_uint(ai, pos)
        arr = []
        for _ in range(ln):
            item, pos = decode_cbor(buf, pos)
            arr.append(item)
        return arr, pos
    if major == 5:
        ln, pos = read_uint(ai, pos)
        mp = {}
        for _ in range(ln):
            k, pos = decode_cbor(buf, pos)
            v, pos = decode_cbor(buf, pos)
            mp[k] = v
        return mp, pos
    if major == 6:
        _tag, pos = read_uint(ai, pos)
        return decode_cbor(buf, pos)
    if major == 7:
        if ai == 20:
            return False, pos
        if ai == 21:
            return True, pos
        if ai == 22:
            return None, pos
        val, pos = read_uint(ai, pos)
        return val, pos
    raise ValueError(f"Unsupported CBOR major type {major}")


def parse_kmkd_blob(blob: bytes) -> dict[str, Any]:
    obj, _ = decode_cbor(blob, 0)
    if not isinstance(obj, list) or len(obj) < 3 or obj[0] != 0x4B4D4B44:
        magic = hex(obj[0]) if isinstance(obj, list) and obj and isinstance(obj[0], int) else repr(obj)
        raise ValueError(f"Unexpected KMKD blob header: {magic}")

    tags: dict[str, Any] = {}

    def collect_map(mp: dict[Any, Any]) -> None:
        for k, v in mp.items():
            if isinstance(k, int) and k > 0xFFFF:
                name = KM_TAG_NAMES.get(k, f"0x{k:08x}")
                tags[name] = v.hex() if isinstance(v, bytes) else v
            elif isinstance(v, dict):
                collect_map(v)

    for elem in obj:
        if isinstance(elem, dict):
            collect_map(elem)
        elif isinstance(elem, bytes) and len(elem) >= 2:
            try:
                inner, _ = decode_cbor(elem, 0)
                if isinstance(inner, dict):
                    collect_map(inner)
            except Exception:
                pass
    return {"kmkd_version": obj[1] if len(obj) > 1 else None, "tags": tags}


def parse_fastboot_getvar(serial: Optional[str], var: str) -> str:
    proc = run_cmd(build_fastboot_cmd(serial, "getvar", var))
    combined = (proc.stdout or "") + "\n" + (proc.stderr or "")
    for line in combined.splitlines():
        m = re.match(rf"^(?:\(bootloader\)\s*)?{re.escape(var)}:\s*(.*)$", line.strip())
        if m:
            return m.group(1).strip()
    if proc.returncode != 0:
        raise RuntimeError(f"fastboot getvar {var} failed: {combined.strip()}")
    return ""


def verify_fastboot(serial: Optional[str], stock_info: Optional[dict[str, Any]]) -> bool:
    print("[Fastboot Mode] Querying PABL-FB OEM RoT state...")
    vars_to_read = [
        "current-slot",
        "unlocked",
        "trailing-boot",
        "oem-rot-status",
        "oem-rot-source",
        "oem-rot-pk-len",
        "oem-rot-pk-sha256",
        "oem-rot-digest-sha256",
        "oem-rot-os-ver",
        "oem-rot-spl",
        "oem-rot-frs",
    ]
    vals = {v: parse_fastboot_getvar(serial, v) for v in vars_to_read}
    for k, v in vals.items():
        print(f"  {k:24s}: {redact_sensitive(v)}")

    proc = run_cmd(build_fastboot_cmd(serial, "oem", "verify-oem-rot"))
    combined = (proc.stdout or "") + "\n" + (proc.stderr or "")
    print("\n[Fastboot Mode] Output of `fastboot oem verify-oem-rot`:")
    for line in combined.splitlines():
        if line.strip():
            print("  " + redact_sensitive(line))

    failures: list[str] = []
    if proc.returncode != 0 or "result: PASS (OEM RoT active)" not in combined:
        failures.append("`fastboot oem verify-oem-rot` did not report result: PASS (OEM RoT active)")
    m_cmd_pk = re.search(r"oem_pk_sha256:\s*([0-9a-f]{64})", combined)
    m_cmd_rot = re.search(r"rot_digest_sha256:\s*([0-9a-f]{64})", combined)
    if not m_cmd_pk or m_cmd_pk.group(1) != vals["oem-rot-pk-sha256"]:
        failures.append("`oem verify-oem-rot` oem_pk_sha256 does not match getvar oem-rot-pk-sha256")
    if not m_cmd_rot or m_cmd_rot.group(1) != vals["oem-rot-digest-sha256"]:
        failures.append("`oem verify-oem-rot` rot_digest_sha256 does not match getvar oem-rot-digest-sha256")
    if vals["unlocked"] != "no":
        failures.append(f"Expected unlocked=no, got {vals['unlocked']!r}")
    if vals["oem-rot-status"] != "ok":
        failures.append(f"Expected oem-rot-status=ok, got {vals['oem-rot-status']!r}")
    if not (
        vals["oem-rot-source"].startswith("vbmeta_system")
        or vals["oem-rot-source"].startswith("vbmeta")
    ):
        failures.append(f"Expected OEM vbmeta source, got {vals['oem-rot-source']!r}")
    try:
        pk_len = int(vals["oem-rot-pk-len"])
        if pk_len <= 0:
            failures.append(f"Invalid oem-rot-pk-len: {pk_len}")
    except ValueError:
        failures.append(f"Non-integer oem-rot-pk-len: {vals['oem-rot-pk-len']!r}")
    if len(vals["oem-rot-pk-sha256"]) != 64:
        failures.append(f"Invalid oem-rot-pk-sha256: {vals['oem-rot-pk-sha256']!r}")
    if len(vals["oem-rot-digest-sha256"]) != 64:
        failures.append(f"Invalid oem-rot-digest-sha256: {vals['oem-rot-digest-sha256']!r}")
    if not (
        vals["oem-rot-frs"].startswith("ready")
        or vals["oem-rot-frs"].startswith("pending-fdr")
    ):
        failures.append(f"Expected oem-rot-frs ready/pending-fdr, got {vals['oem-rot-frs']!r}")
    if "frs_devinfo:" not in combined:
        failures.append("`fastboot oem verify-oem-rot` output missing frs_devinfo line")

    if stock_info is not None:
        if vals["oem-rot-pk-sha256"] != stock_info["pk_sha256"]:
            failures.append(
                f"oem-rot-pk-sha256 mismatch vs stock vbmeta: "
                f"{vals['oem-rot-pk-sha256']} != {stock_info['pk_sha256']}"
            )
        if vals["oem-rot-digest-sha256"] != stock_info["rot_sha256"]:
            failures.append(
                f"oem-rot-digest-sha256 mismatch vs stock vbmeta: "
                f"{vals['oem-rot-digest-sha256']} != {stock_info['rot_sha256']}"
            )

    print(f"\n  Expected Key Attestation verifiedBootKey: {vals['oem-rot-pk-sha256']}")
    if failures:
        print("\nFAIL:")
        for item in failures:
            print(f"  - {item}")
        return False

    print("\nPASS: PABL-FB OEM RoT configuration verified.")
    return True


def select_latest_boot_fblog(files: dict[str, bytes]) -> tuple[str, str]:
    candidates: list[int] = []
    idx_raw = files.get("FASTBOOT/INDEX.TXT")
    if idx_raw is not None:
        m = re.search(r"(\d+)", idx_raw.decode("ascii", "ignore"))
        if m:
            next_slot = int(m.group(1)) % 8
            for step in range(1, 9):
                candidates.append((next_slot - step) % 8)
    for slot in range(8):
        if slot not in candidates:
            candidates.append(slot)

    for slot in candidates:
        name = f"FASTBOOT/FBLOG{slot}.TXT"
        data = files.get(name)
        if data is None:
            continue
        text = data.decode("utf-8", "ignore")
        if "NoAVB KeyMint:" in text:
            return name, text
    raise RuntimeError("No FASTBOOT/FBLOG*.TXT contains 'NoAVB KeyMint:' entry")


def verify_adb(serial: Optional[str], stock_info: Optional[dict[str, Any]]) -> bool:
    print("[ADB Mode] Checking Android runtime Verified Boot & KeyMint state...")
    props = [
        "ro.boot.verifiedbootstate",
        "ro.boot.vbmeta.device_state",
        "ro.boot.flash.locked",
        "ro.boot.slot_suffix",
    ]
    prop_vals: dict[str, str] = {}
    for p in props:
        res = run_cmd(build_adb_cmd(serial, "shell", "getprop", p))
        prop_vals[p] = (res.stdout or "").strip()
        print(f"  {p:30s}: {prop_vals[p]}")

    failures: list[str] = []
    if prop_vals["ro.boot.verifiedbootstate"] != "green":
        failures.append(f"Expected verifiedbootstate=green, got {prop_vals['ro.boot.verifiedbootstate']!r}")
    if prop_vals["ro.boot.vbmeta.device_state"] != "locked":
        failures.append(f"Expected vbmeta.device_state=locked, got {prop_vals['ro.boot.vbmeta.device_state']!r}")
    if prop_vals["ro.boot.flash.locked"] != "1":
        failures.append(f"Expected flash.locked=1, got {prop_vals['ro.boot.flash.locked']!r}")

    su_check = run_cmd(build_adb_cmd(serial, "exec-out", "su", "-c", "id"))
    if su_check.returncode != 0 or "uid=0" not in (su_check.stdout or ""):
        print("\n[ADB Mode] `su` root unavailable; skipped raw vbmeta_system/logfs/metadata checks.")
        if stock_info is not None:
            print(f"  Expected Key Attestation verifiedBootKey: {stock_info['pk_sha256']}")
        if failures:
            print("\nFAIL:")
            for item in failures:
                print(f"  - {item}")
            return False
        print("\nPASS (unprivileged property checks only; run with root `su` for full logfs+blob check).")
        return True

    suffix = prop_vals["ro.boot.slot_suffix"]
    vbmeta_candidates = [
        f"/dev/block/by-name/vbmeta_system{suffix}",
        f"/dev/block/by-name/vbmeta{suffix}",
        "/dev/block/by-name/vbmeta_system",
        "/dev/block/by-name/vbmeta",
    ]
    live_info = None
    live_src = ""
    for dev in vbmeta_candidates:
        proc = run_cmd(
            build_adb_cmd(serial, "exec-out", "su", "-c", f"dd if={dev} bs=65536 count=1 2>/dev/null"),
            binary=True,
        )
        if proc.returncode == 0 and len(proc.stdout) >= 256 and proc.stdout[:4] == b"AVB0":
            live_info = extract_avb0_public_key_and_hashes(proc.stdout)
            live_src = dev.rsplit("/", 1)[-1]
            break

    if live_info is None:
        failures.append("Could not read live OEM AVB0 public key from vbmeta_system/vbmeta partitions")
    else:
        print(f"  live OEM partition            : {live_src} (pk_len={live_info['pk_len']})")
        print(f"  live OEM pk_sha256            : {live_info['pk_sha256']}")
        print(f"  live OEM rot_sha256           : {live_info['rot_sha256']}")
        if stock_info is not None and live_info["pk_sha256"] != stock_info["pk_sha256"]:
            failures.append(
                f"Live {live_src} pk_sha256 mismatch vs stock vbmeta: "
                f"{live_info['pk_sha256']} != {stock_info['pk_sha256']}"
            )

    logfs_proc = run_cmd(
        build_adb_cmd(serial, "exec-out", "su", "-c", "cat /dev/block/by-name/logfs"),
        binary=True,
    )
    if logfs_proc.returncode != 0 or len(logfs_proc.stdout) < 4096:
        failures.append("Failed to read /dev/block/by-name/logfs via adb exec-out su")
    else:
        files = unpack_fat_files(logfs_proc.stdout)
        fblog_name, fblog_txt = select_latest_boot_fblog(files)
        print(f"\n[ADB Mode] Latest PABL-FB boot log: {fblog_name}")
        keymint_lines = [l for l in fblog_txt.splitlines() if "NoAVB KeyMint:" in l]
        for line in keymint_lines:
            print("  " + redact_sensitive(line))

        joined = "\n".join(keymint_lines)
        m_src = re.search(r"PkSrc=(\S+)", joined)
        m_pk = re.search(r"PkSha256=([0-9a-f]{64})", joined)
        m_rot = re.search(r"RotSha256=([0-9a-f]{64})", joined)

        if not m_src or not (m_src.group(1).startswith("vbmeta_system") or m_src.group(1).startswith("vbmeta")):
            failures.append(f"Unexpected PkSrc in {fblog_name}: {m_src.group(1) if m_src else 'missing'}")
        if "KeyMasterSetRotAndBootState -> Success" not in joined:
            failures.append("KeyMasterSetRotAndBootState did not report Success")
        if "SetVerifiedBootHash+SPU -> Success" not in joined:
            failures.append("SetVerifiedBootHash+SPU did not report Success")
        if "KeyMasterGetFRSAndUDS -> Success" not in joined:
            failures.append("KeyMasterGetFRSAndUDS did not report Success")
        if live_info is not None:
            if not m_pk or m_pk.group(1) != live_info["pk_sha256"]:
                failures.append(
                    f"Log PkSha256 mismatch: {m_pk.group(1) if m_pk else 'missing'} != {live_info['pk_sha256']}"
                )
            if not m_rot or m_rot.group(1) != live_info["rot_sha256"]:
                failures.append(
                    f"Log RotSha256 mismatch: {m_rot.group(1) if m_rot else 'missing'} != {live_info['rot_sha256']}"
                )

    blob_proc = run_cmd(
        build_adb_cmd(
            serial,
            "exec-out",
            "su",
            "-c",
            "cat /metadata/vold/metadata_encryption/key/keymaster_key_blob",
        ),
        binary=True,
    )
    if blob_proc.returncode == 0 and len(blob_proc.stdout) > 0:
        try:
            kmkd = parse_kmkd_blob(blob_proc.stdout)
            print("\n[ADB Mode] Live /metadata/vold/metadata_encryption/key/keymaster_key_blob tags:")
            for k, v in kmkd["tags"].items():
                print(f"  {k:24s}: {v}")
        except Exception as exc:
            print(f"\n[ADB Mode] Warning: could not decode keymaster_key_blob CBOR: {exc}")

    if live_info is not None:
        print(f"\n  Expected Key Attestation verifiedBootKey: {live_info['pk_sha256']}")

    if failures:
        print("\nFAIL:")
        for item in failures:
            print(f"  - {item}")
        return False

    print("\nPASS: Runtime KeyMint RoT matches live OEM vbmeta_system PublicKey.")
    return True


def detect_mode(serial: Optional[str]) -> str:
    fb = run_cmd(build_fastboot_cmd(serial, "devices"))
    for line in (fb.stdout or "").splitlines():
        if line.strip() and "fastboot" in line:
            return "fastboot"

    ab = run_cmd(build_adb_cmd(serial, "get-state"))
    if ab.returncode == 0 and "device" in (ab.stdout or ""):
        return "adb"

    raise RuntimeError("No fastboot or adb device detected; specify --mode or check USB connection.")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Verify PABL-FB OEM KeyMint RoT unification in Fastboot or Android ADB."
    )
    parser.add_argument(
        "--mode",
        choices=("auto", "fastboot", "adb"),
        default="auto",
        help="Target connection mode (default: auto).",
    )
    parser.add_argument(
        "--stock-vbmeta",
        type=Path,
        default=None,
        help="Optional path to stock vbmeta_system.img / vbmeta.img / boot.img to cross-check OEM PublicKey.",
    )
    parser.add_argument(
        "--serial",
        default=None,
        help="Optional fastboot/adb device serial.",
    )
    args = parser.parse_args()

    stock_info = None
    if args.stock_vbmeta is not None:
        stock_info = extract_avb0_public_key_and_hashes(args.stock_vbmeta.read_bytes())
        print(f"Loaded reference AVB0 PK ({stock_info['pk_len']} B) from {args.stock_vbmeta}")
        print(f"  Reference pk_sha256 : {stock_info['pk_sha256']}")
        print(f"  Reference rot_sha256: {stock_info['rot_sha256']}\n")

    mode = detect_mode(args.serial) if args.mode == "auto" else args.mode
    ok = verify_fastboot(args.serial, stock_info) if mode == "fastboot" else verify_adb(args.serial, stock_info)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
