#!/usr/bin/env python3
"""
Verify rebuilt PakalaPkg Android boot images and SM8750 UEFI FD payloads
against OnePlus Ace 5 Pro (hummer / 24811) hardware and No-AVB requirements.
"""

import gzip
import hashlib
import json
import lzma
import re
import struct
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "output"
UNPACKED = ROOT / "unpacked_uefi_app"
HUMMER_OVERLAY_DIR = ROOT / "src_overlay" / "Platforms" / "PakalaPkg" / "Device" / "oneplus-hummer"
HUMMER_DEV_DIR = HUMMER_OVERLAY_DIR


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def align_up(val: int, align: int) -> int:
    return (val + align - 1) & ~(align - 1)


def parse_bootimg(path: Path) -> dict:
    raw = path.read_bytes()
    magic = raw[:8]
    assert magic == b"ANDROID!", f"{path.name}: invalid magic {magic!r}"
    kernel_size, ramdisk_size, os_version, header_size = struct.unpack_from("<IIII", raw, 8)
    header_version = struct.unpack_from("<I", raw, 40)[0]
    page_size = 4096
    kernel_off = align_up(header_size, page_size) if header_size else page_size
    if kernel_off == 0:
        kernel_off = page_size
    kernel_blob = raw[kernel_off : kernel_off + kernel_size]
    assert len(kernel_blob) == kernel_size, f"{path.name}: truncated kernel payload"
    payload = gzip.decompress(kernel_blob)
    return {
        "file": str(path),
        "total_size": len(raw),
        "sha256": sha256_bytes(raw),
        "header_version": header_version,
        "header_size": header_size,
        "os_version_raw": f"0x{os_version:08x}",
        "hdr_v1_cmdline": raw[0x40:0x23F].split(b"\x00", 1)[0].decode("ascii", errors="replace"),
        "kernel_size": kernel_size,
        "ramdisk_size": ramdisk_size,
        "decompressed_size": len(payload),
        "payload": payload,
    }


def check_bootshim(bootshim: bytes) -> dict:
    assert len(bootshim) == 0x70, f"Expected 0x70 bytes BootShim, got {len(bootshim)}"
    assert bootshim[0x38:0x3C] == b"ARM\x64", f"Missing ARM64 magic in BootShim: {bootshim[0x38:0x3C]!r}"
    # Check trailing/embedded literal constants UEFI_BASE (0xFF300000) & UEFI_SIZE (0x00400000)
    u32s = struct.unpack("<" + "I" * (len(bootshim) // 4), bootshim)
    u64s = [struct.unpack_from("<Q", bootshim, i)[0] for i in range(0, len(bootshim) - 7, 4)]
    has_base = (0xFF300000 in u32s) or (0xFF300000 in u64s)
    has_size = (0x00400000 in u32s) or (0x00400000 in u64s)
    assert has_base and has_size, f"BootShim missing 0xFF300000 / 0x00400000 constants"

    ref_bs = UNPACKED / "BootShim.bin"
    ref_sha = sha256_bytes(ref_bs.read_bytes()) if ref_bs.exists() else None
    cur_sha = sha256_bytes(bootshim)
    return {
        "size": len(bootshim),
        "sha256": cur_sha,
        "matches_ref_bootshim": (cur_sha == ref_sha) if ref_sha else None,
        "ref_sha256": ref_sha,
    }


def parse_fv(fv_bytes: bytes) -> dict:
    sig = fv_bytes[0x28:0x2C]
    assert sig == b"_FVH", f"Invalid FV signature {sig!r}"
    fv_len = struct.unpack_from("<Q", fv_bytes, 0x20)[0]
    hdr_len = struct.unpack_from("<H", fv_bytes, 0x30)[0]
    assert fv_len <= len(fv_bytes), f"FV length {fv_len} > buffer {len(fv_bytes)}"

    # Walk FFS files
    off = align_up(hdr_len, 8)
    files = []
    while off + 24 <= fv_len:
        # Check empty padding (0xFF or 0x00)
        hdr = fv_bytes[off : off + 24]
        if hdr == b"\xff" * 24 or hdr == b"\x00" * 24:
            break
        f_guid = str(uuid.UUID(bytes_le=hdr[:16]))
        f_type = hdr[18]
        f_attr = hdr[19]
        f_size = int.from_bytes(hdr[20:23], "little")
        f_state = hdr[23]
        hdr_sz = 24
        if f_attr & 0x01:  # FFS_ATTRIB_LARGE_FILE
            if off + 32 > fv_len:
                break
            f_size = struct.unpack_from("<Q", fv_bytes, off + 24)[0]
            hdr_sz = 32
        if f_size < hdr_sz or off + f_size > fv_len:
            break

        body = fv_bytes[off + hdr_sz : off + f_size]
        sections = parse_sections(body)
        ui = next((s["data"].decode("utf-16le", "ignore").rstrip("\x00") for s in sections if s["type"] == 0x15), "")
        files.append({
            "guid": f_guid,
            "type": f_type,
            "size": f_size,
            "ui": ui,
            "sections": sections,
        })
        off = align_up(off + f_size, 8)

    return {
        "fv_length": fv_len,
        "file_count": len(files),
        "files": files,
    }


def parse_sections(body: bytes) -> list:
    res = []
    off = 0
    while off + 4 <= len(body):
        s_size = int.from_bytes(body[off : off + 3], "little")
        s_type = body[off + 3]
        hdr_sz = 4
        if s_size == 0xFFFFFF:
            if off + 8 > len(body):
                break
            s_size = struct.unpack_from("<I", body, off + 4)[0]
            hdr_sz = 8
        if s_size < hdr_sz or off + s_size > len(body):
            break
        res.append({"type": s_type, "data": body[off + hdr_sz : off + s_size]})
        off = align_up(off + s_size, 4)
    return res


def extract_inner_fv(fd_bytes: bytes) -> tuple[dict, dict, bytes]:
    outer = parse_fv(fd_bytes)
    comp_guid = "9e21fd93-9c72-4c15-8c4b-e77f1db2d792"
    comp_file = next((f for f in outer["files"] if f["guid"] == comp_guid), None)
    assert comp_file is not None, "Missing compressed FvMain container FFS in outer FV"
    guid_sec = next((s for s in comp_file["sections"] if s["type"] == 0x02), None)
    assert guid_sec is not None, "Missing EFI_SECTION_GUID_DEFINED in outer FV"
    # EFI_GUID_DEFINED_SECTION body (after 4-byte common section header): GUID(16) + DataOffset(2) + Attr(2)
    sec_guid = str(uuid.UUID(bytes_le=guid_sec["data"][:16]))
    data_offset, _attrs = struct.unpack_from("<HH", guid_sec["data"], 16)
    # DataOffset in EFI_GUID_DEFINED_SECTION is relative to start of section header (4 bytes earlier)
    lzma_blob = guid_sec["data"][data_offset - 4 :]
    inner_stream = lzma.decompress(lzma_blob)
    # Inside decompressed inner stream is an EFI_SECTION_FIRMWARE_VOLUME_IMAGE (type 0x17)
    inner_secs = parse_sections(inner_stream)
    fv_sec = next((s for s in inner_secs if s["type"] == 0x17), None)
    assert fv_sec is not None, f"Missing FV_IMAGE section inside LZMA stream (guid={sec_guid})"
    inner = parse_fv(fv_sec["data"])
    return outer, inner, fv_sec["data"]


def has_arm64_movz_imm16(pe: bytes, imm16: int) -> bool:
    # MOVZ Wd, #imm16 -> opcode 0x52800000 | (imm16 << 5) | Rd (bits 0..4)
    target = 0x52800000 | ((imm16 & 0xFFFF) << 5)
    for off in range(0, len(pe) - 3, 4):
        insn = struct.unpack_from("<I", pe, off)[0]
        if (insn & 0xFFFFFFE0) == target:
            return True
    return False


def has_arm64_lt_30000(pe: bytes) -> bool:
    if (
        has_arm64_movz_imm16(pe, 30000)
        or has_arm64_movz_imm16(pe, 29999)
        or has_le_u32(pe, 30000)
    ):
        return True
    # MOVZ Xd, #30000 (64-bit) or Clang strength-reduction:
    # `lsr xN, xM, #4` (0xD344FC00) followed by `cmp xN, #1875` (0xF11D4C1F, 1875*16 == 30000)
    movz64_target = 0xD2800000 | ((30000 & 0xFFFF) << 5)
    cmp_1875 = 0xF100001F | (1875 << 10)
    for off in range(0, len(pe) - 7, 4):
        insn1 = struct.unpack_from("<I", pe, off)[0]
        if (insn1 & 0xFFFFFFE0) == movz64_target:
            return True
        if (insn1 & 0xFFFFFC00) == 0xD344FC00:
            rd1 = insn1 & 0x1F
            for d in (4, 8):
                if off + d + 4 <= len(pe):
                    insn2 = struct.unpack_from("<I", pe, off + d)[0]
                    if (insn2 & 0xFFFFFC1F) == cmp_1875 and ((insn2 >> 5) & 0x1F) == rd1:
                        return True
    return False


def has_le_u32(pe: bytes, val: int) -> bool:
    return struct.pack("<I", val) in pe


def check_mem_pair(pe: bytes, addr: int, length: int) -> bool:
    return struct.pack("<QQ", addr, length) in pe


def raw_to_rva_pe(pe: bytes, raw_off: int) -> int:
    e_lfanew = struct.unpack_from("<I", pe, 0x3C)[0]
    nsec = struct.unpack_from("<H", pe, e_lfanew + 6)[0]
    opt_sz = struct.unpack_from("<H", pe, e_lfanew + 20)[0]
    sh = e_lfanew + 24 + opt_sz
    for i in range(nsec):
        off = sh + i * 40
        _vsz, rva, rsz, rptr = struct.unpack_from("<4I", pe, off + 8)
        if rptr <= raw_off < rptr + rsz:
            return rva + (raw_off - rptr)
    return raw_off


def find_adrp_add_refs(pe: bytes, target_rva: int) -> list[int]:
    e_lfanew = struct.unpack_from("<I", pe, 0x3C)[0]
    nsec = struct.unpack_from("<H", pe, e_lfanew + 6)[0]
    opt_sz = struct.unpack_from("<H", pe, e_lfanew + 20)[0]
    sh = e_lfanew + 24 + opt_sz
    text_rva, text_rsz, text_ptr = 0, 0, 0
    for i in range(nsec):
        off = sh + i * 40
        name = pe[off : off + 8].rstrip(b"\x00")
        if name == b".text":
            _vsz, text_rva, text_rsz, text_ptr = struct.unpack_from("<4I", pe, off + 8)
            break
    assert text_rsz > 0, "Missing .text section in PE"
    refs = []
    target_page = target_rva & ~0xFFF
    target_lo = target_rva & 0xFFF
    for rel in range(0, text_rsz - 8, 4):
        insn1 = struct.unpack_from("<I", pe, text_ptr + rel)[0]
        if (insn1 & 0x9F000000) != 0x90000000:
            continue
        rd = insn1 & 0x1F
        imm21 = (((insn1 >> 5) & 0x7FFFF) << 2) | ((insn1 >> 29) & 3)
        if imm21 & (1 << 20):
            imm21 -= 1 << 21
        pc_rva = text_rva + rel
        page = (pc_rva & ~0xFFF) + (imm21 << 12)
        if page != target_page:
            continue
        for d in range(4, 24, 4):
            if rel + d + 4 > text_rsz:
                break
            insn2 = struct.unpack_from("<I", pe, text_ptr + rel + d)[0]
            if (insn2 & 0xFF800000) == 0x91000000:
                rd2 = insn2 & 0x1F
                rn2 = (insn2 >> 5) & 0x1F
                sh2 = (insn2 >> 22) & 1
                imm12 = ((insn2 >> 10) & 0xFFF) << (12 if sh2 else 0)
                if rd2 == rd and rn2 == rd and imm12 == target_lo:
                    refs.append(pc_rva)
                    break
    return refs


def has_arm64_dc_cvac(pe: bytes) -> bool:
    # ARM64 `dc cvac, <Xt>` instruction encoding: 0xD50B7A20 | Rt (Rt = 0..30)
    for off in range(0, len(pe) - 3, 4):
        insn = struct.unpack_from("<I", pe, off)[0]
        if (insn & 0xFFFFFFE0) == 0xD50B7A20:
            return True
    return False


def verify_bds_linuxloader_only(bds_pe: bytes) -> dict:
    bl_raw = bds_pe.find("Bootloader Menu".encode("utf-16le") + b"\x00\x00")
    assert bl_raw >= 0, "BdsDxe missing 'Bootloader Menu' boot option label"
    bl_rva = raw_to_rva_pe(bds_pe, bl_raw)
    bl_refs = find_adrp_add_refs(bds_pe, bl_rva)
    assert bl_refs, f"BdsDxe has no ADRP+ADD ref to 'Bootloader Menu' (RVA 0x{bl_rva:x})"

    disabled_labels = ["Internal Storage", "USB Storage", "PXE Network", "FFU Loader"]
    disabled_status = {}
    for lbl in disabled_labels:
        raw_off = bds_pe.find(lbl.encode("utf-16le") + b"\x00\x00")
        if raw_off < 0:
            disabled_status[lbl] = "absent"
        else:
            rva = raw_to_rva_pe(bds_pe, raw_off)
            refs = find_adrp_add_refs(bds_pe, rva)
            assert not refs, f"BdsDxe still actively references disabled option {lbl!r} at {[hex(x) for x in refs]}"
            disabled_status[lbl] = "unreferenced"

    assert b"[M2c/5]" not in bds_pe, (
        "BdsDxe still contains debug milestone [M2c/5] log"
    )
    return {
        "bootloader_menu_refs": [f"0x{x:x}" for x in bl_refs],
        "disabled_options": disabled_status,
    }


def collect_inf_guids(ext_dir: Path) -> set[str]:
    guids = set()
    for inf in (ext_dir / "Binaries").rglob("*.inf"):
        txt = inf.read_text(encoding="utf-8", errors="ignore")
        m = re.search(r"FILE_GUID\s*=\s*([0-9A-Fa-f-]+)", txt)
        if m:
            guids.add(str(uuid.UUID(m.group(1))))
    return guids


def inspect_target_image(img_path: Path, expected_hv: int, mode: str) -> dict:
    boot = parse_bootimg(img_path)
    assert boot["header_version"] == expected_hv, f"{img_path.name}: expected v{expected_hv}, got v{boot['header_version']}"
    assert boot["decompressed_size"] == 0x400070, f"{img_path.name}: unexpected payload size {boot['decompressed_size']}"

    bootshim = boot["payload"][:0x70]
    fd_bytes = boot["payload"][0x70:]
    assert len(fd_bytes) == 0x400000, f"Unexpected FD size {len(fd_bytes)}"

    bs_info = check_bootshim(bootshim)
    outer, inner, _ = extract_inner_fv(fd_bytes)

    outer_uis = {f["ui"] for f in outer["files"] if f["ui"]}
    assert "uefiplat.cfg" in outer_uis, f"{img_path.name}: uefiplat.cfg missing from outer FV"

    inner_uis = {f["ui"]: f for f in inner["files"] if f["ui"]}
    inner_by_guid = {f["guid"]: f for f in inner["files"]}
    inner_guids = set(inner_by_guid.keys())

    required_mu = [
        "SimpleFbDxe",
        "RamPartitionDxe",
        "ConPlatformDxe",
        "ConSplitterDxe",
        "GraphicsConsoleDxe",
        "PrintDxe",
        "Fat",
        "EdkShell",
        "BootMenu",
        "FrontPage",
        "LinuxLoader",
        "SmBiosTableDxe",
        "AcpiTables",
    ]
    missing_mu = [name for name in required_mu if name not in inner_uis]
    assert not missing_mu, f"{img_path.name}: missing Mu modules {missing_mu}"

    def get_pe(mod_ui: str) -> bytes:
        f = inner_uis[mod_ui]
        sec = next((s for s in f["sections"] if s["type"] in (0x10, 0x12)), None)
        assert sec is not None, f"{img_path.name}: {mod_ui} has no PE32/TE section"
        return sec["data"]

    def get_pe_by_guid(mod_guid: str) -> bytes:
        f = inner_by_guid[mod_guid]
        sec = next((s for s in f["sections"] if s["type"] in (0x10, 0x12)), None)
        assert sec is not None, f"{img_path.name}: GUID {mod_guid} has no PE32/TE section"
        return sec["data"]

    def get_pei_pe() -> bytes:
        sec_mod = next((f for f in outer["files"] if f["type"] == 3), None)
        assert sec_mod is not None, "Missing PeiUniCore SEC module in outer FV"
        sec = next((s for s in sec_mod["sections"] if s["type"] in (0x10, 0x12)), None)
        assert sec is not None, "PeiUniCore missing PE32/TE section"
        return sec["data"]

    fb_pe = get_pe("SimpleFbDxe")
    ram_pe = get_pe("RamPartitionDxe")
    smbios_pe = get_pe("SmBiosTableDxe")
    ll_pe = get_pe("LinuxLoader")
    pei_pe = get_pei_pe()

    assert b"PakalaSecFinder" in pei_pe, f"{img_path.name}: PeiUniCore missing PakalaSecFinder"
    assert b"Scheduler Protocol Address not found (variant 1)" not in pei_pe, (
        f"{img_path.name}: PeiUniCore still contains upstream broken SecProtocolFinderLib"
    )
    assert b"Display Reserved" in pei_pe and b"Project Mu on Surface Duo" in pei_pe, (
        f"{img_path.name}: PeiUniCore missing FrameBufferSerialPortLib (USE_SCREEN_FOR_SERIAL_OUTPUT=1)"
    )
    assert b"UEFI RESV" in pei_pe, (
        f"{img_path.name}: PeiUniCore missing UEFI RESV ring-buffer logger"
    )
    assert b"Skipping low RAM entry" in ram_pe, (
        f"{img_path.name}: RamPartitionDxe missing underflow fix"
    )

    bds_boot_order = None

    if mode == "hummer":
        glink_guid = "7942a7eb-b7d5-4e2e-b908-831e4de55b58"
        expected_qcom = collect_inf_guids(HUMMER_DEV_DIR)
        expected_qcom.discard(glink_guid)
        missing_qcom = sorted(expected_qcom - inner_guids)
        assert not missing_qcom, f"{img_path.name}: missing hummer Qcom DXEs: {missing_qcom}"
        assert glink_guid not in inner_guids, f"{img_path.name}: GlinkDxe ({glink_guid}) should be omitted"

        bds_pe = get_pe("BdsDxe")
        bds_boot_order = verify_bds_linuxloader_only(bds_pe)
        assert has_arm64_dc_cvac(fb_pe), (
            f"{img_path.name}: SimpleFbDxe missing dc cvac (WriteBackDataCacheRange)"
        )
        assert b"UEFI RESV" in ll_pe, (
            f"{img_path.name}: LinuxLoader missing BaseDebugLibSerialPort / UEFI RESV logger"
        )
        assert b"[M1/5]" not in bds_pe and b"[M2b/5]" not in bds_pe, (
            f"{img_path.name}: BdsDxe still contains debug milestone wait banners"
        )
        assert b"[M3/5]" not in ll_pe and b"[M4/5]" not in ll_pe and b"[M5b/5]" not in ll_pe, (
            f"{img_path.name}: LinuxLoader still contains debug milestone wait banners"
        )
        assert b"\v[Fastboot] Log output confined to bottom 1/3" in ll_pe, (
            f"{img_path.name}: LinuxLoader missing bottom 1/3 Fastboot log window banner"
        )

        hummer_expected_patches = {
            "ClockDxe": [
                (0x040C4, "13000014"),
            ],
            "SPMIDxe": [
                (0x0157C, "00008052c0035fd6"),
                (0x02DA8, "00008052c0035fd6"),
            ],
            "PmicDxe": [
                (0x1AB1C, "00008052c0035fd6"),
                (0x2485C, "00008052c0035fd6"),
            ],
            "QcomChargerDxeLA": [
                (0x0FD00, "e0031faa"),
                (0x0FD08, "22038052"),
            ],
            "QcomWDogDxe": [
                (0x022EC, "00008052c0035fd6"),
            ],
            "UFSDxe": [
                (0x0A998, "210080d2cd050094"),
                (0x114C4, "e00313aa0100805281fcff9703000014"),
                (0x131FC, "800640b9087c1453088d2f511fad0571a20700541f2003d51f2003d51f2003d51f2003d5"),
                (0x13494, "a00640b9087c1453088d2f511fad057102fcff541f2003d51f2003d51f2003d51f2003d5"),
                (0x1AF88, "00008052c0035fd6"),
            ],
            "ButtonsDxe": [
                (0x039E0, "f3031faa7c000014"),
            ],
            "UsbConfigDxe": [
                (0x03F9C, "6e000014"),
                (0x04BB0, "09000014"),
            ],
        }
        apriori_file = inner_by_guid.get("fc510ee7-ffdc-11d4-bd41-0080c73c8881")
        assert apriori_file is not None, f"{img_path.name}: missing DXE APRIORI file"
        apriori_raw = next(
            (s["data"] for s in apriori_file["sections"] if s["type"] == 0x19),
            None,
        )
        assert apriori_raw is not None and (len(apriori_raw) % 16) == 0, (
            f"{img_path.name}: malformed DXE APRIORI raw section"
        )
        apriori_guids = [
            str(uuid.UUID(bytes_le=apriori_raw[i : i + 16])).lower()
            for i in range(0, len(apriori_raw), 16)
        ]
        for dep_guid_name, dep_guid in [
            ("UsbPwrCtrlDxe", "11faed4c-b21f-4d88-8e48-c4c28a1e50df"),
            ("QcomChargerDxeLA", "4bce7f36-428e-4393-99e3-7e0844404dba"),
            ("ChargerExDxe", "2e3042f3-2bb9-463f-8866-56d75b7c4ab0"),
            ("UsbfnDwc3Dxe", "94f8a6a7-dc34-4101-88c1-99179cceae83"),
        ]:
            assert dep_guid in inner_by_guid, (
                f"{img_path.name}: missing {dep_guid_name} ({dep_guid}) in FV"
            )
            assert dep_guid in apriori_guids, (
                f"{img_path.name}: missing {dep_guid_name} ({dep_guid}) in APRIORI"
            )
        idx_usbpwr = apriori_guids.index("11faed4c-b21f-4d88-8e48-c4c28a1e50df")
        idx_qchg = apriori_guids.index("4bce7f36-428e-4393-99e3-7e0844404dba")
        idx_cex = apriori_guids.index("2e3042f3-2bb9-463f-8866-56d75b7c4ab0")
        idx_usbfn = apriori_guids.index("94f8a6a7-dc34-4101-88c1-99179cceae83")
        assert idx_usbpwr < idx_qchg < idx_cex < idx_usbfn, (
            f"{img_path.name}: unexpected charger APRIORI order "
            f"({idx_usbpwr}, {idx_qchg}, {idx_cex}, {idx_usbfn})"
        )

        for drv_name, patches in hummer_expected_patches.items():
            drv_inf = HUMMER_DEV_DIR / "Binaries" / "QcomPkg" / "Drivers" / drv_name / f"{drv_name}.inf"
            inf_txt = drv_inf.read_text(encoding="utf-8")
            m_guid = re.search(r"FILE_GUID\s*=\s*([0-9A-Fa-f-]+)", inf_txt)
            assert m_guid is not None, f"Cannot find {drv_name} FILE_GUID"
            drv_pe = get_pe_by_guid(str(uuid.UUID(m_guid.group(1))))
            for off, patch_hex in patches:
                exp = bytes.fromhex(patch_hex)
                got = drv_pe[off : off + len(exp)]
                assert got == exp, (
                    f"{img_path.name}: {drv_name}.efi patch mismatch @ 0x{off:x}: "
                    f"got {got.hex()}, expected {patch_hex}"
                )

        assert "Panel_AA590_P_3_A0020_dsc_cmd.xml" in inner_uis, (
            f"{img_path.name}: missing Panel_AA590_P_3_A0020_dsc_cmd.xml"
        )

        w_ok = has_arm64_movz_imm16(fb_pe, 1264) or has_le_u32(fb_pe, 1264)
        h_ok = has_arm64_movz_imm16(fb_pe, 2780) or has_le_u32(fb_pe, 2780)
        assert w_ok and h_ok, f"{img_path.name}: SimpleFbDxe does not encode 1264x2780"

        assert b"OnePlus" in smbios_pe and b"CPH2649" in smbios_pe, f"{img_path.name}: SmBiosTableDxe missing OnePlus/CPH2649"

        assert boot["os_version_raw"] == "0x1e00019c", (
            f"{img_path.name}: expected os_version_raw=0x1e00019c (15.0.0 / 2025-12), got {boot['os_version_raw']}"
        )
        assert "root=" in boot["hdr_v1_cmdline"], (
            f"{img_path.name}: boot header [0x40..0x23e] missing 'root=' for stock abl_a IsRootCmdLineUpdated (got {boot['hdr_v1_cmdline']!r})"
        )

        for s in [
            b"Boot to ESP",
            b"Boot to Android",
            b"Android (Trailing Boot)",
            b"Toggle Primary Boot OS",
            b"Reboot to Post-ABL Fastboot",
            b"Reboot to ABL",
            b"Reboot to EDL\x00",
            b"Boot to Alternate Slot",
            b"oem reboot-post-abl",
            b"oem reboot-edl\x00",
            b"oem boot-android\x00",
            b"Rebooting the device into EDL mode",
            b"PM_PON_SOFT_SPARE(0x7148)",
            b"Post-ABL misc cfg CRC mismatch",
            b"LinuxLoader: Post-ABL Fastboot one-shot flag detected",
        ]:
            assert s in ll_pe, f"{img_path.name}: LinuxLoader missing menu/reboot string {s!r}"
        edl_u16 = "EDL".encode("utf-16le") + b"\x00\x00"
        assert edl_u16 in ll_pe, (
            f"{img_path.name}: LinuxLoader missing UTF-16LE STR_RESET_PLAT_SPECIFIC_EDL ('EDL')"
        )
        assert b"DloadCookieAddr" in pei_pe and struct.pack("<I", 0x01FD9000) in pei_pe, (
            f"{img_path.name}: PeiUniCore missing DloadCookieAddr=0x01FD9000 in PlatformConfigurationMap"
        )
        assert (
            struct.pack("<I", 0x4C424150) in ll_pe
            or has_arm64_movz_imm16(ll_pe, 0x4150)
        ), (
            f"{img_path.name}: LinuxLoader missing misc control magic 'PABL' (0x4C424150)"
        )
        spmi_guid_bytes = uuid.UUID("fa5f306b-f47d-4ac4-a47d-882f8204ec30").bytes_le
        assert spmi_guid_bytes in ll_pe, (
            f"{img_path.name}: LinuxLoader missing gQcomSpmiProtocolGuid"
        )
        esp_u16 = "\\EFI\\BOOT\\BOOTAA64.EFI".encode("utf-16le")
        assert esp_u16 in ll_pe, f"{img_path.name}: LinuxLoader missing UTF-16LE BOOTAA64.EFI path"
        for s in [b"Error Reading the secure state", b"VBRwDevice failed with", "devinfo".encode("utf-16le")]:
            assert s in ll_pe, f"{img_path.name}: LinuxLoader missing VB/devinfo check string {s!r}"

        expected_vidpid = struct.pack("<HH", 0x18D1, 0xD00D)
        old_vidpid = struct.pack("<HH", 0x045E, 0x0C2F)
        assert ll_pe.count(expected_vidpid) >= 2, (
            f"{img_path.name}: LinuxLoader missing expected Fastboot USB VID/PID 18D1:D00D (HS+SS)"
        )
        assert old_vidpid not in ll_pe, (
            f"{img_path.name}: LinuxLoader still contains old Surface Duo USB VID/PID 045E:0C2F"
        )
        for s in [
            b"devinfo-source\x00",
            b"Serialno - %a\x00",
            b"Target - OnePlus Ace 5 Pro (hummer / 24811)\x00",
            b"RPMB Region Info - N/A (OnePlus)\x00",
            b"Display - 1264x2780\x00",
            b"Battery Voltage - %u mV (Critical: %u mV, %a)\x00",
            b"LOW, use EDL or leave Stock Fastboot/PABL-FB mode immediately\x00",
            b"Battery Voltage - unavailable\x00",
            b"Warning: unable to read charger flash status (%r), bypassing check\n",
            b"Trailing Boot - present (%a), OEM Key: match (%a)\x00",
            b"Trailing Boot - present (%a), OEM Key: mismatch (%a)\x00",
            b"Trailing Boot - present (%a), OEM Key: no-avb (%a)\x00",
            b"Trailing Boot - absent, OEM Key: ready (%a)\x00",
            b"Trailing Boot - corrupt, OEM Key: ready (%a)\x00",
            b"PABL-FB Version - %a\x00",
            b"\nPost-ABL Fastboot (PABL-FB) for OnePlus Ace 5 Pro (hummer / 24811)\nVolume up/down to browse menu, Power to select\n\n",
            b"rollback-index:%u\x00",
            b"is-userspace\x00",
            b"hummerfastboot\x00",
            b"Unsupported on oneplus-hummer\x00",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing OnePlus Fastboot string {s!r}"
            )
        for forbidden in [
            b" androidboot.lenovo.psn=",
            b" androidboot.lenovo.gsn=",
            b" androidboot.lenovo.wifiaddr=",
            b" androidboot.lenovo.btaddr=",
            b" androidboot.countrycode=",
            b"tb522fastboot",
        ]:
            assert forbidden not in ll_pe, (
                f"{img_path.name}: LinuxLoader still contains Lenovo string {forbidden!r}"
            )
        for old_prompt in [
            b"Press Volume Up or Down button to change selection",
            b"Press Power button to select",
            b"Baseband Version - %a\x00",
            b"Serial Number - %a\x00",
        ]:
            assert old_prompt not in ll_pe, (
                f"{img_path.name}: LinuxLoader still contains legacy prompt string {old_prompt!r}"
            )
        assert has_arm64_lt_30000(ll_pe), (
            f"{img_path.name}: LinuxLoader missing 30000ms Fastboot battery refresh interval"
        )
        # "psn" is legitimately present as a stock `oem oemowninfo-get` field name;
        # Fastboot getvar uses pserialno/gserialno (asserted above).
        for old_s in [b"\x00gsn\x00"]:
            assert old_s not in ll_pe, (
                f"{img_path.name}: LinuxLoader still contains legacy variable {old_s!r}"
            )
        assert (b"metadata\x00" + b"\x00" * 27 + b"partition-size:") not in ll_pe, (
            f"{img_path.name}: LinuxLoader part_info[] still hardcodes metadata (should report raw)"
        )
        for p_entry in [
            b"system\x00" + b"\x00" * 29 + b"partition-size:",
            b"userdata\x00" + b"\x00" * 27 + b"partition-size:",
            b"cache\x00" + b"\x00" * 30 + b"partition-size:",
        ]:
            assert p_entry in ll_pe, (
                f"{img_path.name}: LinuxLoader part_info[] missing {p_entry[:8]!r}"
            )
        for s in [
            b"MarkCurrentSlotSuccessful: Slot %s attr 0x%lx -> 0x%lx",
            b"Error writing primary GPT header",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing A/B slot GPT persistence string {s!r}"
            )

        assert b"Failed to load/authenticate boot image: %r" in ll_pe, (
            f"{img_path.name}: LinuxLoader missing CmdBoot handler string"
        )
        for s in [
            b"oem allow-dangerous-commands\x00",
            b"allow-dangerous-commands\x00",
            b"Fetch is not allowed in Lock State\x00",
            b"Fastboot boot command is not available in locked device",
        ]:
            assert s not in ll_pe, (
                f"{img_path.name}: LinuxLoader unexpectedly retains obsolete dangerous-cmd string {s!r}"
            )
        for s in [
            b"fetch:\x00",
            b"max-fetch-size\x00",
            b"Flashing is not allowed for Critical Partitions\n\x00",
            b"Erase is not allowed for Critical Partitions\n\x00",
            b"misc cleared; Post-ABL persistent config reset and reloaded\x00",
            b"misc flashed; Post-ABL persistent config reloaded\x00",
            "shrm".encode("utf-16le") + b"\x00\x00",
            "cpucp".encode("utf-16le") + b"\x00\x00",
            "storsec".encode("utf-16le") + b"\x00\x00",
            "pvmfw".encode("utf-16le") + b"\x00\x00",
            "persist".encode("utf-16le") + b"\x00\x00",
            "oemowninfo".encode("utf-16le") + b"\x00\x00",
            "modemst".encode("utf-16le") + b"\x00\x00",
            "fsg".encode("utf-16le") + b"\x00\x00",
            "mibib".encode("utf-16le") + b"\x00\x00",
            b"oem allow-rpmb-operations\x00",
            b"allow-rpmb-operations\x00",
            b"allow-rpmb-operations: 1 (volatile)\x00",
            b"oem clearindex\x00",
            b"oem toggle-region\x00",
            b"RPMB operations disabled, enable allow-rpmb-operations first\x00",
            b"Cleared rollback indices: 0..31\x00",
            b"oem toggle-log-display\x00",
            b"log-display\x00",
            b"Usage: fastboot oem toggle-log-display <0|1>\x00",
            b"log-display: 1 (persistent)\x00",
            b"log-display: 0 (persistent)\x00",
            b"Failed to persist log-display setting to misc\x00",
            b"oem record-early-klog\x00",
            b"record-early-klog\x00",
            b"Usage: fastboot oem record-early-klog <0|1>\x00",
            b"record-early-klog: 1 (persistent)\x00",
            b"record-early-klog: 0 (persistent)\x00",
            b"Failed to persist record-early-klog setting to misc\x00",
            b"/soc/qcom_ramoops\x00",
            b"Flash %s success\x00",
            "_ab".encode("utf-16le"),
            b"oem verify-oem-rot\x00",
            b"oem-rot-status\x00",
            b"oem-rot-source\x00",
            b"oem-rot-pk-len\x00",
            b"oem-rot-pk-sha256\x00",
            b"oem-rot-digest-sha256\x00",
            b"oem-rot-os-ver\x00",
            b"oem-rot-spl\x00",
            b"oem-rot-frs\x00",
            b"frs_devinfo: %a",
            b"OEM RoT PASS\x00",
            b"NoAVB KeyMint: PkSha256=%a\n\x00",
            b"NoAVB KeyMint: RotSha256=%a\n\x00",
            b"NoAVB KeyMint: KeyMasterGetFRSAndUDS -> %r\n",
            b"NoAVB KeyMint: VBSendMilestone -> %r\n",
            b"KeyMasterGetFRSAndUDS: Get FRSAndUDS err",
            b"ErasePartition: zeroed head=0x%lx tail=0x%lx (part=0x%lx)\n\x00",
            b"ErasePartition: head zero-wipe failed: %r\n\x00",
            b"0x%llx\x00",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing fetch/dangerous-cmd string {s!r}"
            )
        assert b" 0x%llx\x00" not in ll_pe, (
            f"{img_path.name}: LinuxLoader still contains leading-space partition-size format b' 0x%llx'"
        )
        userdata_part_prefix = (
            b"userdata" + b"\x00" * 28
            + b"partition-size:" + b"\x00" * 49
            + b"partition-type:" + b"\x00" * 49
        )
        ud_off = ll_pe.find(userdata_part_prefix)
        assert ud_off >= 0, f"{img_path.name}: LinuxLoader missing part_info[userdata] struct"
        assert ll_pe[ud_off + 228 : ud_off + 233] == b"f2fs\x00", (
            f"{img_path.name}: LinuxLoader part_info[userdata] type_response is not f2fs"
        )

        logfs_guid_bytes = uuid.UUID("BC0330EB-3410-4951-A617-03898DBE3372").bytes_le
        assert logfs_guid_bytes in ll_pe, (
            f"{img_path.name}: LinuxLoader missing gEfiLogFSPartitionGuid"
        )
        for s in [
            "logfs".encode("utf-16le"),
            "FASTBOOT".encode("utf-16le"),
            "INDEX.TXT".encode("utf-16le"),
            "FBLOG%u.TXT".encode("utf-16le"),
            b"=== Pakala MU_RING_LOG",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing MU_RING_LOG logfs persistence symbol {s!r}"
            )

        for s in [
            b"init_boot\x00",
            "init_boot".encode("utf-16le"),
            b"Failed to load Bootconfig",
            b"DTBO size is too big: 0x%x\n",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing CLO v4/init_boot/bootconfig/DTBO baseline symbol {s!r}"
            )

        for s in [
            b"ramoops.mem_address=0xf3000000",
            b"pakala_ramoops@f3000000",
            "KERNEL".encode("utf-16le"),
            "KLOG%u.TXT".encode("utf-16le"),
            "KPANIC.TXT".encode("utf-16le"),
            "PREVLOG.TXT".encode("utf-16le"),
            b"cmd-boot-start",
            b"exit-bs",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing kernel/crash logfs symbol {s!r}"
            )

        for s in [
            b"GPT entry not found on Lun:%d for partition %s, skipping\n",
            b"Error in GPT header, GUID is not match for %s!\n",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing GPT entry matching symbol {s!r}"
            )
        assert b"Error in GPT header, GUID is not match!\n" not in ll_pe, (
            f"{img_path.name}: LinuxLoader still contains legacy unparametrized GPT GUID mismatch error"
        )

        for s in [
            b"update partition table (erase LUN data)\n",
            b"update partition GPT (don't erase LUN data)\n",
            b"Skipping LUN erase before GPT update\n",
            "partition-erase".encode("utf-16le"),
            b"PatchGpt: backup=0x%lx entries=0x%lx last=0x%lx trail=%u extend=%u\n",
            b"PatchGpt: entry %u [%lu..%lu] overlaps entry %u [%lu..%lu]\n",
            b"GPT: Primary and backup header geometry mismatch\n",
            b"Single-sided GPT requires unlock_critical",
            b"PABL-FB: primary-only GPT; synthesizing backup GPT",
            b"PABL-FB: backup-only GPT; synthesizing primary GPT",
            b"GPT primary entry array CRC mismatch",
            b"GPT backup entry array CRC mismatch",
            b"GPT primary/backup entries mismatch",
            b"WriteGpt: Phase 1 backup GPT flushed",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing safe GPT flash symbol {s!r}"
            )

        abl_hob_guid_bytes = uuid.UUID("6f8e2c41-9b3a-4d7e-a51c-824f913b70e4").bytes_le
        assert b"PrePi: ABL FDT handoff" in pei_pe, (
            f"{img_path.name}: PeiUniCore missing ABL FDT handoff log string"
        )
        assert abl_hob_guid_bytes in pei_pe, (
            f"{img_path.name}: PeiUniCore missing gPakalaAblFdtHobGuid"
        )
        for s in [
            b"QueryKernelMemoryRegion: using PlatformMemoryMap Kernel",
            b"StockABL: FDT=",
            b"BootLinux: using StockABL cmdline",
            b"BootLinux: using StockABL bootconfig",
            b"GetSocDtb: selected DtbIdx=",
            b"GetBoardDtb: selected DtboIdx=",
            b"androidboot.verifiedbootstate=green",
            b"oplusboot.verifiedbootstate=",
            b"androidboot.vbmeta.device_state=locked",
            b"androidboot.vbmeta.digest=",
            b"pabl.erofs\x00",
            b"init.pabl\x00",
            b"/data/s2\x00",
            b"pabl-init: bound /vendor/etc/fstab.qcom",
            b"ShouldStripFirstStageAvb: %s exists but vbmeta_a absent (StockABL NO_AVB)",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing Kernel/StockABL/NO_AVB symbol {s!r}"
            )
        assert b"androidboot.verifiedbootstate=orange" not in ll_pe, (
            f"{img_path.name}: LinuxLoader still contains legacy verifiedbootstate=orange"
        )
        for s in [
            b"trailing-boot\x00",
            b"primary-boot-os\x00",
            b"has-slot:kernel_boot\x00",
            b"partition-type:kernel_boot_a\x00",
            b"has-slot:pabl_fb\x00",
            b"partition-type:pabl_fb_a\x00",
            b"has-slot:raw_boot\x00",
            b"partition-type:raw_boot_a\x00",
            b"Trailing non-zero data at 0x%lx after payload (0x%lx)\x00",
            b"TrailingBoot meta CRC mismatch",
            b"Flashed %s @ 0x%lx (%lu B)",
            b"Kept compact AVB meta (%lu B) for KeyMint",
            b"Flashed PABL-FB to %s (%lu B)",
            b"Trailing kernel preserved (%lu B)",
            b"UEFI/PABL-FB image detected; use 'flash pabl_fb'",
            b"Redirected %s -> trailing kernel (PABL-FB kept)",
            b"Redirected erase %s -> trailing (PABL-FB kept)",
            b"Erased trailing kernel on %s",
            b"Refusing to erase pabl_fb; use 'erase raw_boot'",
            b"Flashed raw %s (%lu B)",
            b"Erased raw %s",
            b"%s lacks PABL-FB; flash pabl_fb or raw_boot",
            b"oem boot-recovery",
            b"detected Recovery boot from StockABL handoff",
            b"boot-linux-exit",
            b"fastboot-init",
            b"pending OTA verification (Successful=0",
            b"androidboot.pabl_fb.ver_code=",
            b"androidboot.pabl_fb.ver_name=",
            b"pabl-fb-version",
            b"pabl-fb-version-code",
            b"PABL-FB update available:",
            b"BootUpdateHint:",
            b"Avoid flashing between 00:00 and 06:00!",
        ]:
            assert s in ll_pe, (
                f"{img_path.name}: LinuxLoader missing trailing boot symbol {s!r}"
            )
        assert uuid.UUID("1b596d0d-481f-cb9b-a305-34826d76c153").bytes_le in ll_pe, (
            f"{img_path.name}: LinuxLoader missing gQcomPmicRtcProtocolGuid"
        )
        assert (
            has_le_u32(ll_pe, 0x55424150)
            or has_arm64_movz_imm16(ll_pe, 0x4150)
        ), (
            f"{img_path.name}: LinuxLoader missing update hint magic 'PABU' (0x55424150)"
        )
        assert (
            has_le_u32(ll_pe, 0x52424150)
            or has_arm64_movz_imm16(ll_pe, 0x4150)
        ), (
            f"{img_path.name}: LinuxLoader missing RTC anchor magic 'PABR' (0x52424150)"
        )
        assert has_le_u32(ll_pe, 0x444C534D) or has_arm64_movz_imm16(ll_pe, 0x534D), (
            f"{img_path.name}: LinuxLoader missing LIVE_RING seal magic 'MSLD'"
        )
        assert has_le_u32(pei_pe, 0x444C534D) or has_arm64_movz_imm16(pei_pe, 0x534D), (
            f"{img_path.name}: PeiUniCore missing LIVE_RING seal magic 'MSLD'"
        )
        for s in [
            b"boot-trailing-auth",
            b"boot-linux-addr",
            b"boot-linux-dt",
            b"boot-linux-pre-ebs",
        ]:
            assert s not in ll_pe, (
                f"{img_path.name}: LinuxLoader unexpectedly contains deduplicated flush tag {s!r}"
            )
        for u16_s in ["kernel_boot", "pabl_fb", "raw_boot", "_ab", "vbmeta_a"]:
            assert u16_s.encode("utf-16le") in ll_pe, (
                f"{img_path.name}: LinuxLoader missing UTF-16LE trailing target {u16_s!r}"
            )
        assert (
            struct.pack("<I", 0x54424150) in ll_pe
            or has_arm64_movz_imm16(ll_pe, 0x4150)
        ), (
            f"{img_path.name}: LinuxLoader missing trailing boot magic 'PABT' (0x54424150)"
        )
        cpudxe_pe = get_pe_by_guid("b8d9777e-d72a-451f-9bdb-bafb52a68415")
        dxe_pe = get_pe("DxeCore")
        for s in [
            b"[EXC] Recursive exception suppressed",
            b"[EXC] Holding 5s before warm reset",
        ]:
            assert s in cpudxe_pe, (
                f"{img_path.name}: ArmCpuDxe missing hardened exception handler symbol {s!r}"
            )
            assert s in dxe_pe, (
                f"{img_path.name}: DxeCore missing hardened exception handler symbol {s!r}"
            )
        assert b"Recursive exception occurred while dumping the CPU state" not in cpudxe_pe, (
            f"{img_path.name}: ArmCpuDxe still contains legacy MemoryProtectionExceptionHandler string"
        )

        mem_checks = {
            "Global SYNC": check_mem_pair(pei_pe, 0x82600000, 0x00100000) and b"Global SYNC" in pei_pe,
            "FD Reserved I": check_mem_pair(pei_pe, 0xA7000000, 0x00400000) and b"FD Reserved I" in pei_pe,
            "DBI Dump": check_mem_pair(pei_pe, 0xB81C0000, 0x05770000) and b"DBI Dump" in pei_pe,
            "DXE Heap Low": check_mem_pair(pei_pe, 0xBE360000, 0x03CA0000) and b"DXE Heap Low" in pei_pe,
            "Qcom Ramoops": check_mem_pair(pei_pe, 0xC2000000, 0x000C0000) and b"Qcom Ramoops" in pei_pe,
            "DXE Heap": check_mem_pair(pei_pe, 0xC20C0000, 0x12D40000) and b"DXE Heap" in pei_pe,
            "Kernel Log": check_mem_pair(pei_pe, 0xF3000000, 0x00200000) and b"Kernel Log" in pei_pe,
            "Display Reserved": check_mem_pair(pei_pe, 0xFC800000, 0x02B00000) and b"Display Reserved" in pei_pe,
            "UEFI FD": check_mem_pair(pei_pe, 0xFF300000, 0x00400000) and b"UEFI FD" in pei_pe,
            "Oplus Ramoops": check_mem_pair(pei_pe, 0x880000000, 0x00240000) and b"Oplus Ramoops" in pei_pe,
        }
        assert all(mem_checks.values()), f"{img_path.name}: OnePlus hummer memory map mismatch {mem_checks}"
    else:
        raise AssertionError(f"Unsupported verify mode: {mode}")

    return {
        "file": str(img_path),
        "total_size": boot["total_size"],
        "sha256": boot["sha256"],
        "header_version": boot["header_version"],
        "os_version_raw": boot["os_version_raw"],
        "kernel_size": boot["kernel_size"],
        "fd_sha256": sha256_bytes(fd_bytes),
        "bootshim": bs_info,
        "outer_ffs_count": outer["file_count"],
        "inner_ffs_count": inner["file_count"],
        "qcom_dxe_count": len(expected_qcom),
        "bds_boot_order": bds_boot_order,
        "mem_checks": mem_checks,
        "status": "PASS",
    }


def verify_tb522_sec_protocol_finder() -> dict:
    """Verify exact 40-byte TE RVA protocol resolution against TB522 stock uefi_a.img."""
    uefi_a = (
        ROOT
        / "TB522_Readback_+2"
        / "GeekFlashTool_Readback_20261211211239100"
        / "uefi_a.img"
    )
    if not uefi_a.exists():
        return {"status": "SKIPPED (local uefi_a.img readback not present)"}
    data = uefi_a.read_bytes()
    fv0_off = data.find(b"_FVH") - 0x28
    fv = data[fv0_off : fv0_off + 0x400000]
    te_off = 0x1000
    while struct.unpack_from("<I", fv, te_off)[0] != 0xAA645A56:
        te_off += 4
    assert 0xA7000000 + te_off == 0xA7001F38, f"Unexpected TE offset 0x{te_off:x}"

    file_size = struct.unpack_from("<I", fv, te_off - 4)[0] & 0xFFFFFF
    te = fv[te_off : te_off + file_size]
    nsec = te[4]
    stripped = struct.unpack_from("<H", te, 6)[0]
    img_base = struct.unpack_from("<Q", te, 16)[0]
    te_hdr_sz = 40

    def te_to_va(off: int) -> int:
        return img_base + off + stripped - te_hdr_sz

    def decode_adrp(insn: int, pc_va: int):
        if (insn & 0x9F000000) != 0x90000000:
            return None
        rd = insn & 0x1F
        if rd == 31:
            return None
        imm21 = (((insn >> 5) & 0x7FFFF) << 2) | ((insn >> 29) & 3)
        if imm21 & (1 << 20):
            imm21 -= 1 << 21
        return rd, (pc_va & ~0xFFF) + (imm21 << 12)

    def decode_add64(insn: int):
        if (insn & 0xFF800000) != 0x91000000:
            return None
        rd, rn = insn & 0x1F, (insn >> 5) & 0x1F
        if rd == 31 or rn == 31:
            return None
        imm12 = ((insn >> 10) & 0xFFF) << (12 if ((insn >> 22) & 1) else 0)
        return rd, rn, imm12

    def is_term(insn: int) -> bool:
        return (
            insn == 0xD65F03C0
            or (insn & 0xFC000000) in (0x94000000, 0x14000000)
        )

    def find_proto(guid_str: str) -> int:
        gbytes = uuid.UUID(guid_str).bytes_le
        guid_off = te.find(gbytes)
        assert guid_off >= 0 and guid_off % 4 == 0
        te_va_start = te_to_va(0)
        te_va_end = te_to_va(file_size)
        guid_va = te_to_va(guid_off)
        code_start = (te_hdr_sz + nsec * 40 + 3) & ~3
        fallback = 0
        for off in range(code_start, file_size - 8, 4):
            a = decode_adrp(struct.unpack_from("<I", te, off)[0], te_to_va(off))
            if not a:
                continue
            rd1, page1 = a
            guid_add_off = 0
            for d in range(4, 24, 4):
                if off + d + 4 > file_size:
                    break
                i2 = struct.unpack_from("<I", te, off + d)[0]
                if is_term(i2):
                    break
                ad = decode_add64(i2)
                if ad and ad[0] == rd1 and ad[1] == rd1:
                    if page1 + ad[2] == guid_va:
                        guid_add_off = off + d
                    break
            if not guid_add_off:
                continue
            ws = max(code_start, off - 28)
            we = min(file_size - 4, guid_add_off + 24)
            cur = off
            while cur > ws:
                cur -= 4
                if is_term(struct.unpack_from("<I", te, cur)[0]):
                    ws = cur + 4
                    break
            for cur in range(guid_add_off + 4, we, 4):
                if is_term(struct.unpack_from("<I", te, cur)[0]):
                    we = cur
                    break
            for cur in range(ws, we - 7, 4):
                pa = decode_adrp(struct.unpack_from("<I", te, cur)[0], te_to_va(cur))
                if not pa or pa[0] == rd1:
                    continue
                prd1, ppage1 = pa
                for dp in range(4, 24, 4):
                    if cur + dp > we:
                        break
                    pi2 = struct.unpack_from("<I", te, cur + dp)[0]
                    if is_term(pi2):
                        break
                    pad = decode_add64(pi2)
                    if pad and pad[0] == prd1 and pad[1] == prd1:
                        cand_va = ppage1 + pad[2]
                        if te_va_start < cand_va < te_va_end and cand_va != guid_va:
                            cand_off = cand_va - te_va_start
                            cand_phys = 0xA7000000 + te_off + cand_off
                            if (cand_phys & 7) == 0:
                                head = struct.unpack_from("<Q", te, cand_off)[0]
                                if (head & 0xFFFF0000) == 0x00010000:
                                    return cand_phys
                            if fallback == 0:
                                fallback = cand_phys
                        break
        return fallback

    sched_phys = find_proto("8ec2bd8d-56d7-49ef-8796-631778f8ebf8")
    dtb_phys = find_proto("3a06e1e8-61f6-11eb-bbed-4b476e2ff6a7")
    assert sched_phys == 0xA703CE48, f"Expected SchedIntf 0xA703CE48, got 0x{sched_phys:x}"
    assert dtb_phys == 0xA703C0E8, f"Expected SecDtb 0xA703C0E8, got 0x{dtb_phys:x}"
    return {
        "xblcore_te_phys": f"0x{0xA7000000 + te_off:08x}",
        "sched_intf_phys": f"0x{sched_phys:08x}",
        "sec_dtb_phys": f"0x{dtb_phys:08x}",
    }


def main() -> None:
    v4_path = OUT / "uefi_hummer_nosb_v4.img"
    report = {
        "hummer_v4": inspect_target_image(v4_path, 4, "hummer"),
    }

    fd_hummer = OUT / "SM8750_EFI_HUMMER_NOSB.fd"
    fd_sha = sha256_bytes(fd_hummer.read_bytes())
    assert fd_sha == report["hummer_v4"]["fd_sha256"], "SM8750_EFI_HUMMER_NOSB.fd does not match v4 img FD payload"
    report["hummer_fd"] = {
        "file": str(fd_hummer),
        "size": fd_hummer.stat().st_size,
        "sha256": fd_sha,
    }

    rep_path = OUT / "verification_report.json"
    rep_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    print("ALL VERIFICATION CHECKS PASSED.")


if __name__ == "__main__":
    main()
