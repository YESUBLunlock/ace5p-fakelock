import json
import lzma
import os
import re
import struct
import uuid
import zlib

ROOT = r"f:\AgentTempWorkzone\self_compiled_edkii_bootloader"
UEFI_APP_IMG = os.path.join(ROOT, "uefi_app.img")
TB_DIR = os.path.join(ROOT, "TB522_Readback_+2", "GeekFlashTool_Readback_20261211211239100")

OUT_UNPACK = os.path.join(ROOT, "unpacked_uefi_app")
OUT_TB = os.path.join(ROOT, "extracted_tb522")
OUT_RM10 = os.path.join(ROOT, "extracted_rm10")

FTYPES = {
    0x01: "RAW", 0x02: "FREEFORM", 0x03: "SEC", 0x04: "PEI_CORE",
    0x05: "DXE_CORE", 0x06: "PEIM", 0x07: "DRIVER", 0x08: "COMBINED_PEIM_DRIVER",
    0x09: "APPLICATION", 0x0A: "MM", 0x0B: "FV_IMAGE", 0xF0: "PAD",
}

STYPES = {
    0x01: "COMPRESSION", 0x02: "GUID_DEFINED", 0x10: "PE32", 0x11: "PIC",
    0x12: "TE", 0x13: "DXE_DEPEX", 0x14: "VERSION", 0x15: "UI",
    0x17: "FV_IMAGE", 0x18: "FREEFORM_SUBTYPE_GUID", 0x19: "RAW", 0x1B: "PEI_DEPEX",
}


def align(v, a):
    return (v + a - 1) & ~(a - 1)


def parse_pe_pdb(pe_bytes):
    for m in re.finditer(b"(?:RSDS.{20}|NB10.{12})([\x20-\x7e]{4,260})", pe_bytes):
        return m.group(1).decode("ascii", "ignore")
    return ""


def parse_sections(sec_buf, fv_collector=None, where="outer"):
    secs = []
    off = 0
    while off + 4 <= len(sec_buf):
        sz = sec_buf[off] | (sec_buf[off + 1] << 8) | (sec_buf[off + 2] << 16)
        stype = sec_buf[off + 3]
        hdr_len = 4
        if sz == 0xFFFFFF:
            if off + 8 > len(sec_buf):
                break
            sz = struct.unpack_from("<I", sec_buf, off + 4)[0]
            hdr_len = 8
        if sz < hdr_len or off + sz > len(sec_buf):
            break
        body = sec_buf[off + hdr_len : off + sz]
        secs.append((stype, body))
        if stype == 0x02 and len(body) >= 20:
            g = str(uuid.UUID(bytes_le=body[:16])).lower()
            doff = struct.unpack_from("<H", body, 16)[0]
            payload = sec_buf[off + doff : off + sz]
            if g == "ee4e5898-3914-4259-9d6e-dc7bd79403cf" and len(payload) > 0:
                dec_lz = lzma.decompress(payload)
                parse_sections(dec_lz, fv_collector, "inner")
        elif stype == 0x17 and fv_collector is not None:
            fv_collector(body, where)
        off = align(off + sz, 4)
    return secs


def parse_fvs(buf, where="outer"):
    entries = []

    def _collect(b, w):
        pos = 0
        while pos < len(b):
            idx = b.find(b"_FVH", pos)
            if idx < 0 or idx < 0x28:
                break
            fv_start = idx - 0x28
            fv_guid = str(uuid.UUID(bytes_le=b[fv_start + 16 : fv_start + 32])).lower()
            fv_len = struct.unpack_from("<Q", b, fv_start + 32)[0]
            hdr_len, _, ext_off = struct.unpack_from("<HHH", b, fv_start + 48)
            ffs_off = fv_start + hdr_len
            if ext_off:
                ext_sz = struct.unpack_from("<I", b, fv_start + ext_off + 16)[0]
                ffs_off = align(fv_start + ext_off + ext_sz, 8)
            fv_end = min(len(b), fv_start + fv_len)
            while ffs_off + 24 <= fv_end:
                hdr = b[ffs_off : ffs_off + 24]
                if hdr == b"\xff" * 24 or hdr == b"\x00" * 24:
                    ffs_off += 8
                    continue
                fguid = str(uuid.UUID(bytes_le=hdr[:16])).lower()
                ftype = hdr[18]
                fattr = hdr[19]
                fsz = hdr[20] | (hdr[21] << 8) | (hdr[22] << 16)
                fhl = 24
                if fattr & 0x01:
                    fsz = struct.unpack_from("<Q", b, ffs_off + 24)[0]
                    fhl = 32
                if fsz < fhl or ffs_off + fsz > fv_end:
                    break
                if ftype != 0xF0:
                    body = b[ffs_off + fhl : ffs_off + fsz]
                    if ftype == 0x01:
                        secs = [(0x19, body)]
                    else:
                        secs = parse_sections(body, _collect, w)
                    ui = next(
                        (s[1].decode("utf-16le", "ignore").rstrip("\x00") for s in secs if s[0] == 0x15),
                        "",
                    )
                    pdb = ""
                    for st, sb in secs:
                        if st in (0x10, 0x12):
                            pdb = parse_pe_pdb(sb)
                            if pdb:
                                break
                    entries.append({
                        "where": w,
                        "fv_guid": fv_guid,
                        "guid": fguid,
                        "type": ftype,
                        "type_name": FTYPES.get(ftype, f"0x{ftype:02x}"),
                        "size": fsz,
                        "ui": ui,
                        "pdb": pdb,
                        "sections": secs,
                    })
                ffs_off = align(ffs_off + fsz, 8)
            pos = fv_end

    _collect(buf, where)
    return entries


def extract_memory_and_config_maps(entries):
    # SimpleFbDxe PE32 contains exact DeviceMemoryMap, PrePi_TE contains DeviceConfigurationMap
    mem_map = []
    cfg_map = []

    fb_entry = next(e for e in entries if e["ui"] == "SimpleFbDxe")
    pe = next(b for st, b in fb_entry["sections"] if st == 0x10)
    data_sec = pe[19456 : 19456 + 3072]
    x_off = data_sec.find(b"XBL DT\x00")
    start = x_off
    while start >= 72:
        prev = data_sec[start - 72 : start]
        _, length = struct.unpack_from("<QQ", prev, 32)
        if length == 0:
            break
        start -= 72

    p = start
    while p + 72 <= len(data_sec):
        e = data_sec[p : p + 72]
        name = e[:32].split(b"\x00", 1)[0].decode("ascii", "replace")
        addr, length, f0, f1, f2, f3, f4, _ = struct.unpack_from("<QQ6I", e, 32)
        mem_map.append({
            "name": name,
            "address": f"0x{addr:08X}",
            "address_int": addr,
            "length": f"0x{length:08X}",
            "length_int": length,
            "hob_option": f0,
            "resource_type": f1,
            "resource_attribute": f"0x{f2:08X}",
            "memory_type": f3,
            "cache_attributes": f4,
        })
        if name == "Terminator":
            break
        p += 72

    prepi_entry = next(e for e in entries if e["guid"] == "3e401783-cc94-4fcd-97bc-bd35ac369d2f")
    te = next(b for st, b in prepi_entry["sections"] if st == 0x12)
    k1 = te.find(b"AllowNonPersistentVarsInRetail\x00")
    k2 = te.find(b"DDRInfoNotifyFlag\x00")
    stride = k2 - k1
    cp = k1
    while cp + stride <= len(te):
        ce = te[cp : cp + stride]
        cname = ce[:64].split(b"\x00", 1)[0].decode("ascii", "replace")
        cval = struct.unpack_from("<Q" if stride == 72 else "<I", ce, 64)[0]
        cfg_map.append({"key": cname, "value": f"0x{cval:X}", "value_int": cval})
        if cname == "Terminator":
            break
        cp += stride

    return mem_map, cfg_map


def unpack_uefi_app():
    os.makedirs(OUT_UNPACK, exist_ok=True)
    raw = open(UEFI_APP_IMG, "rb").read()
    magic = raw[:8].decode("ascii", "replace")
    ksize, rsize, os_ver, hdr_sz, r0, r1, r2, r3, ver = struct.unpack_from("<9I", raw, 8)
    cmdline = raw[44 : 44 + 1536].split(b"\x00", 1)[0].decode("ascii", "replace")
    hdr_info = {
        "total_size": len(raw),
        "magic": magic,
        "header_version": ver,
        "page_size": 4096,
        "kernel_size": ksize,
        "ramdisk_size": rsize,
        "os_version_raw": f"0x{os_ver:08x}",
        "os_version": f"{(os_ver>>25)&0x7f}.{(os_ver>>18)&0x7f}.{(os_ver>>11)&0x7f}",
        "os_patch_level": f"{2000 + ((os_ver>>4)&0x7f):04d}-{os_ver&0xf:02d}",
        "header_size": hdr_sz,
        "cmdline": cmdline,
    }
    open(os.path.join(OUT_UNPACK, "bootimg_header.json"), "w", encoding="utf-8").write(
        json.dumps(hdr_info, indent=2) + "\n"
    )

    dec = zlib.decompress(raw[4096 : 4096 + ksize], 16 + zlib.MAX_WBITS)
    bootshim = dec[:0x70]
    fd = dec[0x70:]
    open(os.path.join(OUT_UNPACK, "BootShim.bin"), "wb").write(bootshim)
    open(os.path.join(OUT_UNPACK, "SM8750_EFI.fd"), "wb").write(fd)

    entries = parse_fvs(fd, "outer")
    by_guid = {e["guid"]: e for e in entries}

    # Dump cfg files & apriori
    for ui in ("uefiplat.cfg", "uefipil.cfg", "BDS_Menu.cfg", "SecParti.cfg"):
        ent = next((e for e in entries if e["ui"] == ui), None)
        if ent:
            raw_b = next(b for st, b in ent["sections"] if st == 0x19)
            open(os.path.join(OUT_UNPACK, ui), "wb").write(raw_b)

    apr = by_guid.get("fc510ee7-ffdc-11d4-bd41-0080c73c8881")
    if apr:
        raw_b = next(b for st, b in apr["sections"] if st == 0x19)
        lines = []
        for i in range(0, len(raw_b), 16):
            ag = str(uuid.UUID(bytes_le=raw_b[i : i + 16])).lower()
            ui = by_guid[ag]["ui"] if ag in by_guid else "UNKNOWN"
            lines.append(f"{i//16:02d}: {ag} {ui}")
        open(os.path.join(OUT_UNPACK, "apriori_dxe.txt"), "w", encoding="utf-8").write("\n".join(lines) + "\n")

    # Dump ACPI tables
    acpi_dir = os.path.join(OUT_UNPACK, "acpi_tables")
    os.makedirs(acpi_dir, exist_ok=True)
    acpi_ent = by_guid.get("7e374e25-8e01-4fee-87f2-390c23c606cd")
    if acpi_ent:
        for st, b in acpi_ent["sections"]:
            if st == 0x19 and len(b) >= 4:
                sig = b[:4].decode("ascii", "replace").strip()
                open(os.path.join(acpi_dir, f"{sig}.aml"), "wb").write(b)

    # Dump Regulatory PNG & Logo BMPs
    assets_dir = os.path.join(OUT_UNPACK, "raw_assets")
    os.makedirs(assets_dir, exist_ok=True)
    reg_ent = by_guid.get("3639357b-b3d7-4c23-209a-0b7491d570ce")
    if reg_ent:
        raw_b = next(b for st, b in reg_ent["sections"] if st == 0x19)
        open(os.path.join(assets_dir, "RegulatoryLogos.png"), "wb").write(raw_b)
    for e in entries:
        if e["type"] == 0x02 and e["ui"] in ("logo1.bmp", "Logo", "FirmwareDeviceTree"):
            raw_b = next((b for st, b in e["sections"] if st == 0x19), None)
            if raw_b:
                fname = f"{e['ui']}_{e['guid'][:8]}.bin"
                if raw_b[:2] == b"BM":
                    fname = f"{e['ui']}_{e['guid'][:8]}.bmp"
                open(os.path.join(assets_dir, fname), "wb").write(raw_b)

    mem_map, cfg_map = extract_memory_and_config_maps(entries)
    open(os.path.join(OUT_UNPACK, "memory_map.json"), "w", encoding="utf-8").write(
        json.dumps(mem_map, indent=2) + "\n"
    )
    open(os.path.join(OUT_UNPACK, "config_map.json"), "w", encoding="utf-8").write(
        json.dumps(cfg_map, indent=2) + "\n"
    )

    inv = [
        {
            "where": e["where"],
            "guid": e["guid"],
            "type": e["type_name"],
            "ui": e["ui"],
            "size": e["size"],
            "pdb": e["pdb"],
        }
        for e in entries
    ]
    open(os.path.join(OUT_UNPACK, "ffs_inventory.json"), "w", encoding="utf-8").write(
        json.dumps(inv, indent=2) + "\n"
    )

    md_lines = [
        "# `uefi_app.img` FFS Inventory",
        "",
        f"Total FFS entries (outer + inner): **{len(inv)}**",
        "",
        "| Where | Type | UI Name | GUID | Size | Build PDB Origin |",
        "|---|---|---|---|---:|---|",
    ]
    for it in inv:
        md_lines.append(
            f"| {it['where']} | {it['type']} | `{it['ui']}` | `{it['guid']}` | {it['size']} | `{it['pdb']}` |"
        )
    open(os.path.join(OUT_UNPACK, "ffs_inventory.md"), "w", encoding="utf-8").write("\n".join(md_lines) + "\n")
    return entries, mem_map, cfg_map


def parse_fdt_nodes(buf):
    magic, _, off_struct, off_strings, _, _, _, _, _, sz_struct = struct.unpack_from(">10I", buf, 0)
    if magic != 0xD00DFEED:
        return []
    out = []
    p = off_struct
    end = off_struct + sz_struct
    path = []
    while p < end:
        tok = struct.unpack_from(">I", buf, p)[0]
        p += 4
        if tok == 1:
            nul = buf.find(b"\x00", p)
            name = buf[p:nul].decode("ascii", "replace")
            p = (nul + 4) & ~3
            path.append(name)
        elif tok == 2:
            if path:
                path.pop()
        elif tok == 3:
            plen, nameoff = struct.unpack_from(">II", buf, p)
            p += 8
            pval = buf[p : p + plen]
            p = (p + plen + 3) & ~3
            snul = buf.find(b"\x00", off_strings + nameoff)
            pname = buf[off_strings + nameoff : snul].decode("ascii", "replace")
            full = "/" + "/".join(x for x in path if x)
            out.append((full, pname, pval))
        elif tok == 9:
            break
    return out


# Mapping from Qcom FFS UI name -> relative INF path inside Binaries/ (matching mu_aloha_platforms)
QCOM_INF_PATHS = {
    "EnvDxeEnhanced": "QcomPkg/Drivers/EnvDxe/EnvDxe.inf",
    "ParserDxe": "QcomPkg/Drivers/ParserDxe/ParserDxe.inf",
    "SerialPortDxe": "QcomPkg/Drivers/SerialPortDxe/SerialPortDxe.inf",
    "VerifiedBootDxe": "QcomPkg/Drivers/VerifiedBootDxe/VerifiedBootDxe.inf",
    "PsStateDxe": "QcomPkg/Drivers/PsStateDxe/PsStateDxe.inf",
    "EmbeddedMonotonicCounter": "QcomPkg/Drivers/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf",
    "ResetRuntimeDxe": "QcomPkg/Drivers/ResetRuntimeDxe/ResetRuntimeDxe.inf",
    "FontDxe": "QcomPkg/Drivers/FontDxe/FontDxe.inf",
    "ChipInfo": "QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf",
    "IPCCDxe": "QcomPkg/Drivers/IPCCDxe/IPCCDxe.inf",
    "SPMI": "QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf",
    "PlatformInfoDxeDriver": "QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf",
    "DALSys": "QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf",
    "HALIOMMU": "QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf",
    "HWIODxeDriver": "QcomPkg/Drivers/HWIODxe/HWIODxe.inf",
    "I2C": "QcomPkg/Drivers/I2CDxe/I2CDxe.inf",
    "DALTLMM": "QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf",
    "CmdDbDxe": "QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf",
    "PwrUtilsDxe": "QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf",
    "RpmhDxe": "QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf",
    "NpaDxe": "QcomPkg/Drivers/NpaDxe/NpaDxe.inf",
    "ULogDxe": "QcomPkg/Drivers/ULogDxe/ULogDxe.inf",
    "VcsDxe": "QcomPkg/Drivers/VcsDxe/VcsDxe.inf",
    "ICBDxe": "QcomPkg/Drivers/ICBDxe/ICBDxe.inf",
    "SmemDxe": "QcomPkg/Drivers/SmemDxe/SmemDxe.inf",
    "ButtonsDxe": "QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf",
    "RmVmDxe": "QcomPkg/Drivers/RmVmDxe/RmVmDxe.inf",
    "SPSSDxe": "QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf",
    "MailboxDxe": "QcomPkg/Drivers/MailboxDxe/MailboxDxe.inf",
    "QcomScmiDxe": "QcomPkg/Drivers/QcomScmiDxe/QcomScmiDxe.inf",
    "Qup": "QcomPkg/Drivers/QupDxe/QupDxe.inf",
    "UFSDxe": "QcomPkg/Drivers/UFSDxe/UFSDxe.inf",
    "UsbConfigDxe": "QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf",
    "ClockDxe": "QcomPkg/Drivers/ClockDxe/ClockDxe.inf",
    "PmicDxe": "QcomPkg/Drivers/PmicDxe/PmicDxe.inf",
    "QcomWDogDxe": "QcomPkg/Drivers/QcomWDogDxe/QcomWDogDxe.inf",
    "ScmDxeCompat": "QcomPkg/Drivers/ScmDxeCompat/ScmDxeCompat.inf",
    "TzDxeLA": "QcomPkg/Drivers/TzDxeLA/TzDxeLA.inf",
    "ShmBridgeDxeLA": "QcomPkg/Drivers/ShmBridgeDxeLA/ShmBridgeDxeLA.inf",
    "QRKSDxe": "QcomPkg/Drivers/QRKSDxe/QRKSDxe.inf",
    "DiskIoDxe": "QcomPkg/Drivers/DiskIoDxe/DiskIoDxe.inf",
    "PartitionDxe": "QcomPkg/Drivers/PartitionDxe/PartitionDxe.inf",
    "RngDxe": "QcomPkg/Drivers/RNGDxe/RngDxe.inf",
    "SimpleTextInOutSerial": "QcomPkg/Drivers/SimpleTextInOutSerialDxe/SimpleTextInOutSerial.inf",
    "SPI": "QcomPkg/Drivers/SPIDxe/SPIDxe.inf",
    "SdccDxe": "QcomPkg/Drivers/SdccDxe/SdccDxe.inf",
    "PmicGlinkDxe": "QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf",
    "UsbPwrCtrlDxe": "QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf",
    "TsensDxe": "QcomPkg/Drivers/TsensDxe/TsensDxe.inf",
    "DDRInfoDxe": "QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf",
    "UsbfnDwc3Dxe": "QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf",
    "XhciPciEmulation": "QcomPkg/Drivers/XhciPciEmulationDxe/XhciPciEmulationDxe.inf",
    "XhciDxe": "QcomPkg/Drivers/XhciDxe/XhciDxe.inf",
    "UsbBusDxe": "QcomPkg/Drivers/UsbBusDxe/UsbBusDxe.inf",
    "UsbMassStorageDxe": "QcomPkg/Drivers/UsbMassStorageDxe/UsbMassStorageDxe.inf",
    "UsbMsdDxe": "QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf",
    "UsbDeviceDxe": "QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf",
    "UsbInitDxe": "QcomPkg/Drivers/UsbInitDxe/UsbInitDxe.inf",
    "UCDxe": "QcomPkg/Drivers/UCDxe/UCDxe.inf",
    "PILDxe": "QcomPkg/Drivers/PILDxe/PILDxe.inf",
    "PILProxyDxe": "QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf",
    "FvDxe": "QcomPkg/Drivers/FvUtilsDxe/FvDxe.inf",
    "ASN1X509Dxe": "QcomPkg/Drivers/ASN1X509Dxe/ASN1X509Dxe.inf",
    "SecRSADxe": "QcomPkg/Drivers/SecRSADxe/SecRSADxe.inf",
    "HSUART": "QcomPkg/Drivers/HSUartDxe/HSUartDxe.inf",
    "GlinkDxe": "QcomPkg/Drivers/GlinkDxe/GlinkDxe.inf",
}

OPEN_SOURCE_INF_MAP = {
    "d6a2cb7f-6a18-4e2f-b43b-9920a733700a": "MdeModulePkg/Core/Dxe/DxeMain.inf",
    "80cf7257-87ab-47f9-a3fe-d50b76d89541": "MdeModulePkg/Universal/PCD/Dxe/Pcd.inf",
    "d93ce3d8-a7eb-4730-8c8e-cc466a9ecc3c": "MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf",
    "6c2004ef-4e0e-4be4-b14c-340eb4aa5891": "MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf",
    "b601f8c4-43b7-4784-95b1-f4226cb40cee": "MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf",
    "b8d9777e-d72a-451f-9bdb-bafb52a68415": "ArmPkg/Drivers/CpuDxe/CpuDxe.inf",
    "de371f7c-dec4-4d21-adf1-593abcc15882": "ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf",
    "4c6e0267-c77d-410d-8100-1495911a989d": "EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf",
    "49ea041e-6752-42ca-b0b1-7344fe2546b7": "ArmPkg/Drivers/TimerDxe/TimerDxe.inf",
    "26e06c9c-53d0-0136-5d54-64f38de2fb59": "AndromedaPkg/Driver/RamPartitionDxe/RamPartitionDxe.inf",
    "cd3bafb6-50fb-4fe8-8e4e-ab74d2c1a600": "MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf",
    "907125c0-a5f1-11e3-a3fe-a3198b49350c": "MdeModulePkg/Universal/FvSimpleFileSystemDxe/FvSimpleFileSystemDxe.inf",
    "961578fe-b6b7-44c3-af35-6bc705cd2b1f": "FatPkg/EnhancedFatDxe/Fat.inf",
    "cbd2e4d5-7068-4ff5-b462-9822b4ad8d60": "MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf",
    "f099d67f-71ae-4c36-b2a3-dceb0eb2b7d8": "MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf",
    "b336f62d-4135-4a55-ae4e-4971bbf0885d": "EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf",
    "79e4a61c-ed73-4312-94fe-e3e7563362a9": "MdeModulePkg/Universal/PrintDxe/PrintDxe.inf",
    "9b680fce-ad6b-4f3a-b60b-f59899003443": "MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf",
    "42857f0a-13f2-4b21-8a23-53d3f714b840": "MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf",
    "348c4d62-bfbd-4882-9ece-c80bb1c4783b": "MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf",
    "6d33944a-ec75-4855-a54d-809c75241f6c": "MdeModulePkg/Universal/BdsDxe/BdsDxe.inf",
    "dcfd1e6d-788d-4ffc-8e1b-ca2f75651a92": "AndromedaPkg/Driver/SimpleFbDxe/SimpleFbDxe.inf",
    "51ccf399-4fdf-4e55-a45b-e123f84d456a": "MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf",
    "408edcec-cf6d-477c-a5a8-b4844e3de281": "MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf",
    "cccb0c28-4b24-11d5-9a5a-0090273fc14d": "MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf",
}


def build_binaries_bundle(out_dir, source_entries, uapp_entries, include_glink=True):
    bin_dir = os.path.join(out_dir, "Binaries")
    raw_dir = os.path.join(bin_dir, "RawFiles")
    os.makedirs(raw_dir, exist_ok=True)

    src_by_ui = {e["ui"]: e for e in source_entries if e["ui"]}
    src_by_guid = {e["guid"]: e for e in source_entries}
    uapp_by_guid = {e["guid"]: e for e in uapp_entries}

    # 1. Extract Qcom Binary DXEs
    dxe_dsc_lines = ["[Components.common]"]
    dxe_inc_lines = []
    guid_to_inf = {}

    for ui, rel_inf in QCOM_INF_PATHS.items():
        if ui == "GlinkDxe" and not include_glink:
            continue
        ent = src_by_ui.get(ui)
        if not ent:
            # fallback lookup by guid from uapp_entries
            u_ent = next((e for e in uapp_entries if e["ui"] == ui), None)
            if u_ent:
                ent = src_by_guid.get(u_ent["guid"])
        if not ent:
            print(f"  [WARN] Missing Qcom binary driver {ui} in {out_dir}")
            continue

        inf_abs = os.path.join(bin_dir, rel_inf.replace("/", os.sep))
        mod_dir = os.path.dirname(inf_abs)
        os.makedirs(mod_dir, exist_ok=True)
        base_name = os.path.splitext(os.path.basename(rel_inf))[0]

        pe = next((b for st, b in ent["sections"] if st == 0x10), None)
        depex = next((b for st, b in ent["sections"] if st == 0x13), None)
        if not pe:
            continue

        open(os.path.join(mod_dir, f"{base_name}.efi"), "wb").write(pe)
        bin_entries = []
        if depex:
            open(os.path.join(mod_dir, f"{base_name}.depex"), "wb").write(depex)
            bin_entries.append(f"   DXE_DEPEX|{base_name}.depex|*")
        bin_entries.append(f"   PE32|{base_name}.efi|*")

        inf_txt = (
            "[Defines]\n"
            "  INF_VERSION    = 0x0001001B\n"
            f"  BASE_NAME      = {base_name}\n"
            f"  FILE_GUID      = {ent['guid'].upper()}\n"
            "  MODULE_TYPE    = DXE_DRIVER\n"
            "  VERSION_STRING = 1.0\n"
            "  ENTRY_POINT    = EfiEntry\n\n"
            "[Binaries.AARCH64]\n"
            + "\n".join(bin_entries)
            + "\n\n[Depex]\n  TRUE\n"
        )
        open(inf_abs, "w", encoding="utf-8", newline="\n").write(inf_txt)

        pkg_rel = "$(PACKAGE_NAME)/Device/$(TARGET_DEVICE)/Binaries/" + rel_inf
        dxe_dsc_lines.append(f"  {pkg_rel}")
        dxe_inc_lines.append(f"  INF {pkg_rel}")
        guid_to_inf[ent["guid"]] = pkg_rel

    # 2. Extract FREEFORM RawFiles (Panels, cfg files, logo1.bmp)
    raw_entries = []
    seen_raw_guids = set()
    for ent in source_entries:
        if ent["where"] == "inner" and ent["type"] == 0x02 and ent["ui"]:
            ui = ent["ui"]
            if ui.startswith("Panel_") or ui in ("PanelSimConfig.csv", "logo1.bmp", "uefipil.cfg", "BDS_Menu.cfg", "SecParti.cfg"):
                raw_b = next((b for st, b in ent["sections"] if st == 0x19), None)
                if raw_b is not None:
                    open(os.path.join(raw_dir, ui), "wb").write(raw_b)
                    raw_entries.append((ent["guid"].upper(), ui))
                    seen_raw_guids.add(ent["guid"])

    # Ensure BDS_Menu.cfg, SecParti.cfg, uefipil.cfg, uefiplat.cfg exist (copy from uapp if absent in TB522)
    for cfg_ui in ("uefiplat.cfg", "uefipil.cfg", "BDS_Menu.cfg", "SecParti.cfg"):
        u_ent = next((e for e in uapp_entries if e["ui"] == cfg_ui), None)
        if u_ent:
            raw_b = next(b for st, b in u_ent["sections"] if st == 0x19)
            dst = os.path.join(raw_dir, cfg_ui)
            if not os.path.exists(dst):
                open(dst, "wb").write(raw_b)
            if cfg_ui != "uefiplat.cfg" and u_ent["guid"] not in seen_raw_guids:
                raw_entries.append((u_ent["guid"].upper(), cfg_ui))
                seen_raw_guids.add(u_ent["guid"])

    for fg, ui in raw_entries:
        dxe_inc_lines.append(
            f"  FILE FREEFORM = {fg} {{\n"
            f"    SECTION UI = \"{ui}\"\n"
            f"    SECTION RAW = $(PACKAGE_NAME)/Device/$(TARGET_DEVICE)/Binaries/RawFiles/{ui}\n"
            f"  }}"
        )

    # 3. Generate APRIORI.inc matching uefi_app.img's exact APRIORI order
    apr_ent = uapp_by_guid["fc510ee7-ffdc-11d4-bd41-0080c73c8881"]
    apr_raw = next(b for st, b in apr_ent["sections"] if st == 0x19)
    apr_lines = ["APRIORI DXE {"]
    skipped_apr = []
    for i in range(0, len(apr_raw), 16):
        ag = str(uuid.UUID(bytes_le=apr_raw[i : i + 16])).lower()
        if ag in OPEN_SOURCE_INF_MAP:
            apr_lines.append(f"  INF {OPEN_SOURCE_INF_MAP[ag]}")
        elif ag in guid_to_inf:
            apr_lines.append(f"  INF {guid_to_inf[ag]}")
        else:
            skipped_apr.append(ag)
    apr_lines.append("}")
    if skipped_apr:
        apr_lines.append("# Skipped unknown APRIORI GUIDs (absent in uefi_app FV): " + ", ".join(skipped_apr))

    open(os.path.join(out_dir, "DXE.dsc.inc"), "w", encoding="utf-8", newline="\n").write(
        "\n".join(dxe_dsc_lines) + "\n"
    )
    open(os.path.join(out_dir, "DXE.inc"), "w", encoding="utf-8", newline="\n").write(
        "\n".join(dxe_inc_lines) + "\n"
    )
    open(os.path.join(out_dir, "APRIORI.inc"), "w", encoding="utf-8", newline="\n").write(
        "\n".join(apr_lines) + "\n"
    )
    print(f"Generated {out_dir}: {len(guid_to_inf)} Qcom DXEs, {len(raw_entries)} RawFiles, skipped APRIORI={skipped_apr}")


def extract_tb522():
    os.makedirs(OUT_TB, exist_ok=True)
    # 1. xbl_config_a.img FDT @ 0x8074
    xc = open(os.path.join(TB_DIR, "xbl_config_a.img"), "rb").read()
    buf = xc[0x8074:]
    ts = struct.unpack_from(">I", buf, 4)[0]
    props = parse_fdt_nodes(buf[:ts])

    mem_nodes = {}
    order = []
    uefi_int = {}
    uefi_str = {}
    for full, pn, pv in props:
        if full.startswith("/soc/memorymap/memory@") or full.startswith("/soc/registermap/memory@"):
            if full not in mem_nodes:
                mem_nodes[full] = {}
                order.append(full)
            mem_nodes[full][pn] = pv
        elif full == "/sw/uefi/int_param" and len(pv) == 8:
            uefi_int[pn] = struct.unpack(">Q", pv)[0]
        elif full == "/sw/uefi/str_param":
            uefi_str[pn] = pv.rstrip(b"\x00").decode("ascii", "replace")

    tb_mem = []
    for k in order:
        d = mem_nodes[k]
        lbl = d.get("mem-label", b"?\x00")[:-1].decode("ascii", "replace")
        addr, length = struct.unpack(">QQ", d["reg"])
        tb_mem.append({
            "kind": "MEM" if "/memorymap/" in k else "REG",
            "label": lbl,
            "address": f"0x{addr:08X}",
            "address_int": addr,
            "length": f"0x{length:08X}",
            "length_int": length,
            "build_hob": d["build-hob"][0],
            "resource_type": d["resource-type"][0],
            "resource_attribute": f"0x{struct.unpack('>I', d['resource-attribute'])[0]:08X}",
            "memory_type": d["memory-type"][0],
            "cache_attributes": f"0x{d['cache-attributes'][0]:02X}",
        })
    open(os.path.join(OUT_TB, "tb522_xbl_memory_map.json"), "w", encoding="utf-8").write(
        json.dumps(tb_mem, indent=2) + "\n"
    )
    open(os.path.join(OUT_TB, "tb522_xbl_uefi_params.json"), "w", encoding="utf-8").write(
        json.dumps({"int_param": uefi_int, "str_param": uefi_str}, indent=2) + "\n"
    )

    # 2. First board DTB from vendor_boot_a.img
    vb = open(os.path.join(TB_DIR, "vendor_boot_a.img"), "rb").read()
    vram_sz = struct.unpack_from("<I", vb, 24)[0]
    hdr_sz, dtb_sz = struct.unpack_from("<II", vb, 28 + 2048 + 20)
    dtb_off = align(hdr_sz, 4096) + align(vram_sz, 4096)
    dtb_blob = vb[dtb_off : dtb_off + dtb_sz]
    first_ts = struct.unpack_from(">I", dtb_blob, 4)[0]
    open(os.path.join(OUT_TB, "tb522_first_dtb.dtb"), "wb").write(dtb_blob[:first_ts])

    # 3. Parse TB522 uefi_a.img FVs
    ub = open(os.path.join(TB_DIR, "uefi_a.img"), "rb").read()
    tb_entries = parse_fvs(ub, "inner")
    return tb_entries


if __name__ == "__main__":
    uapp_entries, _, _ = unpack_uefi_app()
    tb_entries = extract_tb522()
    build_binaries_bundle(OUT_TB, tb_entries, uapp_entries, include_glink=True)
    build_binaries_bundle(OUT_RM10, uapp_entries, uapp_entries, include_glink=False)
    print("Done unpacking and extracting!")
