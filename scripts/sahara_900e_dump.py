#!/usr/bin/env python3
r"""
Selective Qualcomm Sahara 64-bit Memory Debug dumper over \\.\COM10.
Dumps non-DDR crash/context regions plus targeted DDR diagnostic slices
(XBL UEFI_Log, FD_Reserved_I, Info_Blk/Log_Buffer, DBI_Dump, DXE_Heap/ALOG,
Display_Reserved, UEFI_FD) into ramdump_900e/.
"""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
import struct
import sys
import time
from pathlib import Path

OUT_DIR = Path(r"f:\AgentTempWorkzone\self_compiled_edkii_bootloader\ramdump_900e")
COM_PORT = r"\\.\COM10"

GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value
PURGE_RXABORT = 0x0002
PURGE_TXABORT = 0x0001
PURGE_RXCLEAR = 0x0008
PURGE_TXCLEAR = 0x0004

SAHARA_HELLO = 0x01
SAHARA_HELLO_RESP = 0x02
SAHARA_MEMORY_DEBUG = 0x09
SAHARA_MEMORY_READ = 0x0A
SAHARA_64_BITS_MEMORY_DEBUG = 0x10
SAHARA_64_BITS_MEMORY_READ = 0x11
SAHARA_RESET_STATE_MACHINE = 0x13
SAHARA_MODE_MEMORY_DEBUG = 0x02


class COMMTIMEOUTS(ctypes.Structure):
    _fields_ = [
        ("ReadIntervalTimeout", wintypes.DWORD),
        ("ReadTotalTimeoutMultiplier", wintypes.DWORD),
        ("ReadTotalTimeoutConstant", wintypes.DWORD),
        ("WriteTotalTimeoutMultiplier", wintypes.DWORD),
        ("WriteTotalTimeoutConstant", wintypes.DWORD),
    ]


class DCB(ctypes.Structure):
    _fields_ = [
        ("DCBlength", wintypes.DWORD),
        ("BaudRate", wintypes.DWORD),
        ("fBinary", wintypes.DWORD, 1),
        ("fParity", wintypes.DWORD, 1),
        ("fOutxCtsFlow", wintypes.DWORD, 1),
        ("fOutxDsrFlow", wintypes.DWORD, 1),
        ("fDtrControl", wintypes.DWORD, 2),
        ("fDsrSensitivity", wintypes.DWORD, 1),
        ("fTXContinueOnXoff", wintypes.DWORD, 1),
        ("fOutX", wintypes.DWORD, 1),
        ("fInX", wintypes.DWORD, 1),
        ("fErrorChar", wintypes.DWORD, 1),
        ("fNull", wintypes.DWORD, 1),
        ("fRtsControl", wintypes.DWORD, 2),
        ("fAbortOnError", wintypes.DWORD, 1),
        ("fDummy2", wintypes.DWORD, 17),
        ("wReserved", wintypes.WORD),
        ("XonLim", wintypes.WORD),
        ("XoffLim", wintypes.WORD),
        ("ByteSize", wintypes.BYTE),
        ("Parity", wintypes.BYTE),
        ("StopBits", wintypes.BYTE),
        ("XonChar", ctypes.c_char),
        ("XoffChar", ctypes.c_char),
        ("ErrorChar", ctypes.c_char),
        ("EofChar", ctypes.c_char),
        ("EvtChar", ctypes.c_char),
        ("wReserved1", wintypes.WORD),
    ]


kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.CreateFileW.restype = wintypes.HANDLE
kernel32.CreateFileW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE
]


class WinSerial:
    def __init__(self, port: str, timeout_ms: int = 3000):
        self.h = kernel32.CreateFileW(
            port, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, 0, None
        )
        if self.h == INVALID_HANDLE_VALUE:
            raise OSError(ctypes.get_last_error(), f"CreateFileW({port}) failed")
        dcb = DCB()
        dcb.DCBlength = ctypes.sizeof(DCB)
        if kernel32.GetCommState(self.h, ctypes.byref(dcb)):
            dcb.BaudRate = 115200
            dcb.ByteSize = 8
            dcb.Parity = 0
            dcb.StopBits = 0
            dcb.fBinary = 1
            dcb.fDtrControl = 1
            dcb.fRtsControl = 1
            kernel32.SetCommState(self.h, ctypes.byref(dcb))
        kernel32.SetupComm(self.h, 1024 * 1024, 1024 * 1024)
        self.set_timeout(timeout_ms)
        kernel32.PurgeComm(self.h, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT)

    def set_timeout(self, read_const_ms: int):
        to = COMMTIMEOUTS(20, 0, read_const_ms, 0, 5000)
        kernel32.SetCommTimeouts(self.h, ctypes.byref(to))

    def read_exact(self, n: int) -> bytes:
        buf = bytearray()
        while len(buf) < n:
            chunk = ctypes.create_string_buffer(n - len(buf))
            got = wintypes.DWORD(0)
            ok = kernel32.ReadFile(self.h, chunk, n - len(buf), ctypes.byref(got), None)
            if not ok:
                raise OSError(ctypes.get_last_error(), "ReadFile failed")
            if got.value == 0:
                raise TimeoutError(f"Timeout reading {n} bytes (got {len(buf)})")
            buf.extend(chunk.raw[: got.value])
        return bytes(buf)

    def write(self, data: bytes):
        written = wintypes.DWORD(0)
        ok = kernel32.WriteFile(self.h, data, len(data), ctypes.byref(written), None)
        if not ok or written.value != len(data):
            raise OSError(ctypes.get_last_error(), f"WriteFile failed ({written.value}/{len(data)})")

    def close(self):
        if self.h and self.h != INVALID_HANDLE_VALUE:
            kernel32.CloseHandle(self.h)
            self.h = None


def read_sahara_packet(ser: WinSerial) -> tuple[int, bytes]:
    hdr = ser.read_exact(8)
    cmd, length = struct.unpack("<II", hdr)
    if length < 8 or length > 0x10000:
        raise ValueError(f"Unexpected Sahara packet cmd=0x{cmd:x} len={length}")
    body = ser.read_exact(length - 8) if length > 8 else b""
    return cmd, hdr + body


def sahara_read_mem(ser: WinSerial, is64: bool, addr: int, size: int, chunk_sz: int = 0x80000) -> bytes:
    out = bytearray()
    off = 0
    while off < size:
        cur = min(chunk_sz, size - off)
        if is64:
            pkt = struct.pack("<IIQQ", SAHARA_64_BITS_MEMORY_READ, 24, addr + off, cur)
        else:
            pkt = struct.pack("<IIII", SAHARA_MEMORY_READ, 16, addr + off, cur)
        ser.write(pkt)
        out.extend(ser.read_exact(cur))
        off += cur
    return bytes(out)


def parse_memory_table(raw: bytes, is64: bool) -> list[dict]:
    entries = []
    if is64:
        rec_sz = 64  # <QQQ20s20s -> 24 + 40 = 64 (or 8+8+8+20+20)
        assert len(raw) % rec_sz == 0, f"Unexpected 64-bit table len {len(raw)}"
        for i in range(0, len(raw), rec_sz):
            save_pref, mem_base, length, desc, fname = struct.unpack_from("<QQQ20s20s", raw, i)
            entries.append({
                "save_pref": save_pref,
                "mem_base": mem_base,
                "mem_base_hex": f"0x{mem_base:016x}",
                "length": length,
                "length_hex": f"0x{length:x}",
                "desc": desc.split(b"\x00", 1)[0].decode("ascii", "replace"),
                "filename": fname.split(b"\x00", 1)[0].decode("ascii", "replace"),
            })
    else:
        rec_sz = 52
        assert len(raw) % rec_sz == 0, f"Unexpected 32-bit table len {len(raw)}"
        for i in range(0, len(raw), rec_sz):
            save_pref, mem_base, length, desc, fname = struct.unpack_from("<III20s20s", raw, i)
            entries.append({
                "save_pref": save_pref,
                "mem_base": mem_base,
                "mem_base_hex": f"0x{mem_base:08x}",
                "length": length,
                "length_hex": f"0x{length:x}",
                "desc": desc.split(b"\x00", 1)[0].decode("ascii", "replace"),
                "filename": fname.split(b"\x00", 1)[0].decode("ascii", "replace"),
            })
    return entries


def decode_mu_ringlog(rbuf: bytes, expected_magic: int, out_path: Path, label: str) -> None:
    if len(rbuf) < 16:
        return
    magic, write_idx, total_written, capacity = struct.unpack_from("<IIII", rbuf, 0)
    if magic == expected_magic and 0 < capacity <= len(rbuf) - 16:
        payload = rbuf[16 : 16 + capacity]
        if total_written <= capacity:
            ordered = payload[:total_written]
        else:
            w = write_idx % capacity
            ordered = payload[w:] + payload[:w]
        txt = ordered.decode("utf-8", errors="replace")
        out_path.write_text(txt, encoding="utf-8", newline="\n")
        lines = txt.splitlines()
        print(f"  Decoded {label} ({total_written} bytes written, {len(lines)} lines) -> {out_path.name}")
        for tail_line in lines[-12:]:
            print(f"    | {tail_line}")


def decode_ramoops_buffer(slot: bytes, out_path: Path, label: str) -> None:
    if len(slot) <= 12:
        return
    sig, start, size = struct.unpack_from("<III", slot, 0)
    if sig != 0x43474244:  # PERSISTENT_RAM_SIG ('DBGC')
        return
    buf_cap = len(slot) - 12
    data = slot[12:]
    if size == 0:
        return
    if size >= buf_cap:
        w = start % buf_cap
        ordered = data[w:] + data[:w]
    elif start == size:
        ordered = data[:size]
    else:
        w = start % buf_cap
        valid = min(size, buf_cap)
        if w >= valid:
            ordered = data[w - valid : w]
        else:
            ordered = data[buf_cap - (valid - w) :] + data[:w]
    txt = ordered.decode("utf-8", errors="replace")
    out_path.write_text(txt, encoding="utf-8", newline="\n")
    lines = txt.splitlines()
    print(f"  Decoded {label} (start={start}, size={size}, {len(lines)} lines) -> {out_path.name}")


def main() -> None:
    parser = argparse.ArgumentParser(description="Selective Qualcomm Sahara 64-bit Memory Debug dumper")
    parser.add_argument("--port", default=COM_PORT, help=f"Serial device path (default: {COM_PORT})")
    parser.add_argument("--out-dir", default=str(OUT_DIR), help=f"Output directory (default: {OUT_DIR})")
    args = parser.parse_args()

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    ser = WinSerial(args.port, timeout_ms=2500)
    try:
        try:
            cmd, pkt = read_sahara_packet(ser)
        except TimeoutError:
            print("No initial HELLO received, sending SAHARA_RESET_STATE_MACHINE...")
            ser.write(struct.pack("<II", SAHARA_RESET_STATE_MACHINE, 8))
            time.sleep(0.2)
            cmd, pkt = read_sahara_packet(ser)

        if cmd == SAHARA_HELLO:
            _, _, ver, min_ver, max_cmd_len, mode, *_ = struct.unpack("<IIIIIIIIIIII", pkt)
            print(f"HELLO: ver={ver} min_ver={min_ver} max_cmd_len={max_cmd_len} cur_mode={mode}")
            resp = struct.pack(
                "<IIIIIIIIIIII",
                SAHARA_HELLO_RESP, 48, ver, min_ver, 0, SAHARA_MODE_MEMORY_DEBUG,
                0, 0, 0, 0, 0, 0,
            )
            ser.write(resp)
            cmd, pkt = read_sahara_packet(ser)
        else:
            print(f"Initial packet cmd=0x{cmd:x} len={len(pkt)}")

        if cmd == SAHARA_64_BITS_MEMORY_DEBUG:
            is64 = True
            _, _, table_addr, table_len = struct.unpack("<IIQQ", pkt)
        elif cmd == SAHARA_MEMORY_DEBUG:
            is64 = False
            _, _, table_addr, table_len = struct.unpack("<IIII", pkt)
        else:
            raise RuntimeError(f"Expected MEMORY_DEBUG packet, got cmd=0x{cmd:x} raw={pkt.hex()}")

        print(f"Sahara Memory Debug: is64={is64} table_addr=0x{table_addr:x} table_len=0x{table_len:x}")
        ser.set_timeout(5000)
        table_raw = sahara_read_mem(ser, is64, table_addr, table_len, chunk_sz=table_len)
        (out_dir / "memory_table.bin").write_bytes(table_raw)

        entries = parse_memory_table(table_raw, is64)
        (out_dir / "memory_table.json").write_text(json.dumps(entries, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"Parsed {len(entries)} Sahara memory table entries.")
        for idx, e in enumerate(entries):
            print(f"  [{idx:02d}] {e['filename']:20s} desc={e['desc']:20s} base={e['mem_base_hex']} len={e['length_hex']}")

        # 1. Dump all non-DDR / small regions (<= 128 MB)
        for e in entries:
            fn = e["filename"].strip() or f"region_{e['mem_base_hex']}.bin"
            safe_fn = "".join(c if c.isalnum() or c in "._-" else "_" for c in fn)
            base = e["mem_base"]
            length = e["length"]
            if length == 0:
                continue
            if base >= 0x80000000 and length > 0x08000000:
                print(f"Skipping large DDR bank {safe_fn} ({e['mem_base_hex']}, {e['length_hex']}) for selective slicing...")
                continue
            if length > 0x08000000:
                print(f"Skipping huge region {safe_fn} ({e['length_hex']})")
                continue
            data = sahara_read_mem(ser, is64, base, length)
            (out_dir / safe_fn).write_bytes(data)
            print(f"  Dumped {safe_fn} ({len(data)} bytes)")

        # 2. Dump targeted DDR diagnostic slices
        ddr_slices = [
            ("ddr_0x81A00000_xbldt.bin", 0x81A00000, 0x40000),
            ("ddr_0x81CE4000_uefilog.bin", 0x81CE4000, 0x10000),
            ("ddr_0x81D00000_smem.bin", 0x81D00000, 0x200000),
            ("ddr_0xA7000000_fd_resv1.bin", 0xA7000000, 0x400000),
            ("ddr_0xA7600000_info_log_stack.bin", 0xA7600000, 0x50000),
            ("ddr_0xA7ED9000_mu_ringlog.bin", 0xA7ED9000, 0x10000),
            ("ddr_0xB8000000_xbl_ramdump.bin", 0xB8000000, 0x1C0000),
            ("ddr_0xB81C0000_dbi_dump_head.bin", 0xB81C0000, 0x1000000),
            ("ddr_0xBD930000_dxe_heap_hobs.bin", 0xBD930000, 0x800000),
            ("ddr_0xD7C00000_dxe_heap_top_stack.bin", 0xD7C00000, 0x400000),
            ("ddr_0xF3000000_kernel_log_rings.bin", 0xF3000000, 0x200000),
            ("ddr_0xFC800000_display_head.bin", 0xFC800000, 0x200000),
            ("ddr_0xFF300000_uefi_fd.bin", 0xFF300000, 0x400000),
        ]

        def addr_covered(addr: int, sz: int) -> bool:
            for e in entries:
                if e["mem_base"] <= addr and (addr + sz) <= (e["mem_base"] + e["length"]):
                    return True
            return False

        for fname, addr, sz in ddr_slices:
            if not addr_covered(addr, sz):
                print(f"  WARN: slice {fname} (0x{addr:x}+0x{sz:x}) not covered by memory table, skipping.")
                continue
            data = sahara_read_mem(ser, is64, addr, sz)
            (out_dir / fname).write_bytes(data)
            print(f"  Dumped slice {fname} ({len(data)} bytes)")

        ring_path = out_dir / "ddr_0xA7ED9000_mu_ringlog.bin"
        if ring_path.exists():
            decode_mu_ringlog(ring_path.read_bytes(), 0x474C554D, out_dir / "mu_ringlog.txt", "Mu RingLog")

        klog_path = out_dir / "ddr_0xF3000000_kernel_log_rings.bin"
        if klog_path.exists():
            kbuf = klog_path.read_bytes()
            if len(kbuf) >= 0x120000:
                decode_mu_ringlog(kbuf[0x100000:0x110000], 0x474C554D, out_dir / "live_ringlog.txt", "LIVE_RING")
                decode_mu_ringlog(kbuf[0x110000:0x120000], 0x474F4C50, out_dir / "prev_ringlog.txt", "PREV_RING")
                decode_ramoops_buffer(kbuf[0x0C0000:0x100000], out_dir / "ramoops_console.txt", "ramoops console")
                for slot_idx in range(6):
                    off = slot_idx * 0x20000
                    decode_ramoops_buffer(
                        kbuf[off : off + 0x20000],
                        out_dir / f"ramoops_dmesg_{slot_idx}.txt",
                        f"ramoops dmesg {slot_idx}",
                    )

        print("Sahara selective 900E memory dump COMPLETED cleanly.")
    finally:
        ser.close()


if __name__ == "__main__":
    main()
