#!/usr/bin/env python3
"""
Verified binary format parsers, serializers, and Xenos texture codecs for
Tony Hawk's American Wasteland (Xbox 360 / Xenon).

All multi-byte integers/floats are Big-Endian unless explicitly noted (DXT
blocks after endian un-swap are standard little-endian BC1/BC3/BC5).
"""
from __future__ import annotations

import binascii
import ctypes
import math
import os
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import List, Optional, Sequence, Tuple

# =============================================================================
# 1. Validated Neversoft QBKey (CRC32 ^ 0xFFFFFFFF, lowercase, backslashes)
# =============================================================================

QBKEY_LAST = 0xB524565F        # qbkey_ns("last")
QBKEY_THPS7_HUMAN = 0x39937D56 # qbkey_ns("thps7_human")


def qbkey_ns(s: str) -> int:
    data = s.lower().replace("/", "\\").encode("latin1")
    return (binascii.crc32(data) ^ 0xFFFFFFFF) & 0xFFFFFFFF


assert qbkey_ns("last") == QBKEY_LAST
assert qbkey_ns("thps7_human") == QBKEY_THPS7_HUMAN


# =============================================================================
# 2. Exact Okumura LZSS (sub_82080600) via compiled C library + fallback
# =============================================================================

_LZSS_LIB = None


def _get_lzss_lib():
    global _LZSS_LIB
    if _LZSS_LIB is not None:
        return _LZSS_LIB
    so_path = Path(__file__).resolve().parent / "liblzss_thaw.so"
    if so_path.is_file():
        lib = ctypes.CDLL(str(so_path))
        lib.thaw_lzss_decode.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t
        ]
        lib.thaw_lzss_decode.restype = ctypes.c_int64
        lib.thaw_lzss_encode.argtypes = [
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t
        ]
        lib.thaw_lzss_encode.restype = ctypes.c_int64
        _LZSS_LIB = lib
    return _LZSS_LIB


def lzss_decode(src: bytes) -> bytes:
    lib = _get_lzss_lib()
    if lib is not None:
        n = lib.thaw_lzss_decode(src, len(src), None, 0)
        if n < 0:
            raise ValueError("thaw_lzss_decode sizing failed")
        buf = ctypes.create_string_buffer(n)
        n2 = lib.thaw_lzss_decode(src, len(src), buf, n)
        if n2 != n:
            raise ValueError(f"thaw_lzss_decode length mismatch: {n2} != {n}")
        return buf.raw

    # Pure-Python fallback (matches sub_82080600 identically)
    ring = bytearray([0x20] * 4096)
    r = 4078
    flags = 0
    sp = 0
    slen = len(src)
    out = bytearray()
    while sp < slen:
        flags >>= 1
        if (flags & 0x100) == 0:
            if sp >= slen:
                break
            flags = src[sp] | 0xFF00
            sp += 1
        if flags & 1:
            if sp >= slen:
                break
            c = src[sp]
            sp += 1
            out.append(c)
            ring[r] = c
            r = (r + 1) & 0xFFF
        else:
            if sp + 1 >= slen:
                break
            lo = src[sp]
            hi = src[sp + 1]
            sp += 2
            pos = ((hi & 0xF0) << 4) | lo
            length = (hi & 0x0F) + 3
            for _ in range(length):
                c = ring[pos]
                out.append(c)
                ring[r] = c
                r = (r + 1) & 0xFFF
                pos = (pos + 1) & 0xFFF
    return bytes(out)


def lzss_encode(src: bytes) -> bytes:
    lib = _get_lzss_lib()
    if lib is None:
        raise RuntimeError(
            "liblzss_thaw.so is required for fast LZSS encoding; compile tools/lzss_thaw.c"
        )
    out_cap = len(src) + (len(src) // 8) + 64
    buf = ctypes.create_string_buffer(out_cap)
    n = lib.thaw_lzss_encode(src, len(src), buf, out_cap)
    if n < 0:
        raise RuntimeError("thaw_lzss_encode failed")
    return buf.raw[:n]


# =============================================================================
# 3. PAK / PAB Archive (standalone .pak and split .pak + .pab)
# =============================================================================

@dataclass
class PakEntry:
    ext_key: int
    data_off_rel: int   # offset relative to this entry's header offset in virtual stream
    size: int
    name_key: int
    full_key: int
    unk14: int
    unk18: int
    flags: int
    name_raw: bytes     # 160 bytes if flags & 0x20 else b""
    payload: bytes      # exact entry payload bytes
    hdr_off: int = 0    # header offset in original virtual stream
    abs_off: int = 0    # absolute offset in original virtual stream
    post_pad: bytes = b""  # exact padding bytes immediately after payload up to next entry / EOF

    @property
    def name(self) -> str:
        if not self.name_raw:
            return ""
        return self.name_raw.split(b"\x00", 1)[0].decode("latin1", errors="replace")

    @property
    def is_last(self) -> bool:
        return self.ext_key == QBKEY_LAST or self.name_key == QBKEY_LAST


@dataclass
class PakArchive:
    entries: List[PakEntry]
    toc_pad: bytes           # exact bytes between end of TOC and start of first payload (or end of .pak)
    is_split: bool           # True if .pak + .pab
    pak_size: int            # size of .pak buffer (TOC + toc_pad) when is_split else total size
    pab_pre_pad: bytes = b"" # bytes at start of .pab before first entry (usually b"")


def parse_pak(pak_bytes: bytes, pab_bytes: Optional[bytes] = None) -> PakArchive:
    is_split = pab_bytes is not None
    vstream = pak_bytes + pab_bytes if is_split else pak_bytes
    pak_len = len(pak_bytes)

    raw_entries: List[Tuple[int, int, int, int, int, int, int, int, int, bytes]] = []
    off = 0
    while off + 32 <= pak_len:
        ext, doff, dsz, nk, fk, u14, u18, fl = struct.unpack_from(">8I", pak_bytes, off)
        name_raw = b""
        step = 32
        if fl & 0x20:
            name_raw = pak_bytes[off + 32 : off + 192]
            step = 192
        raw_entries.append((off, ext, doff, dsz, nk, fk, u14, u18, fl, name_raw))
        off += step
        if ext == QBKEY_LAST or nk == QBKEY_LAST:
            break
    toc_end = off

    # Compute absolute offsets in virtual stream
    abs_offs = [e[0] + e[2] for e in raw_entries]
    if is_split:
        toc_pad = pak_bytes[toc_end:]
        first_abs = abs_offs[0] if abs_offs else pak_len
        pab_pre_pad = vstream[pak_len:first_abs]
    else:
        first_abs = abs_offs[0] if abs_offs else len(vstream)
        toc_pad = vstream[toc_end:first_abs]
        pab_pre_pad = b""

    # Sort order of payloads by abs_off (in THAW PAKs, payloads follow TOC order monotonically)
    entries: List[PakEntry] = []
    for idx, (hoff, ext, doff, dsz, nk, fk, u14, u18, fl, nraw) in enumerate(raw_entries):
        aoff = hoff + doff
        payload = vstream[aoff : aoff + dsz]
        if idx + 1 < len(raw_entries):
            next_aoff = raw_entries[idx + 1][0] + raw_entries[idx + 1][2]
            post_pad = vstream[aoff + dsz : next_aoff]
        else:
            post_pad = vstream[aoff + dsz :]
        entries.append(PakEntry(
            ext_key=ext,
            data_off_rel=doff,
            size=dsz,
            name_key=nk,
            full_key=fk,
            unk14=u14,
            unk18=u18,
            flags=fl,
            name_raw=nraw,
            payload=payload,
            hdr_off=hoff,
            abs_off=aoff,
            post_pad=post_pad,
        ))

    return PakArchive(
        entries=entries,
        toc_pad=toc_pad,
        is_split=is_split,
        pak_size=pak_len,
        pab_pre_pad=pab_pre_pad,
    )


def serialize_pak(pak: PakArchive, repack_align: Optional[int] = None) -> Tuple[bytes, Optional[bytes]]:
    """
    Serialize PakArchive back to (pak_bytes, pab_bytes_or_None).

    If repack_align is None: preserves exact original padding (`toc_pad` and each
    entry's `post_pad`) for byte-identical round-trip (Gate G2).
    If repack_align is an int (e.g. 4096): recalculates offsets & 0xCD padding
    after modifying entry payloads, preserving the 4 KiB page alignment of data
    entries and 4 KiB total decompressed archive size.
    """
    # Compute header offsets
    hdr_offs: List[int] = []
    cur_h = 0
    for e in pak.entries:
        hdr_offs.append(cur_h)
        cur_h += 192 if (e.flags & 0x20) else 32
    toc_end = cur_h

    if repack_align is None:
        # Exact round-trip mode
        if pak.is_split:
            pak_buf = bytearray()
            data_buf = bytearray(pak.pab_pre_pad)
            pak_len = toc_end + len(pak.toc_pad)
            cur_v = pak_len + len(pak.pab_pre_pad)
            for idx, e in enumerate(pak.entries):
                doff = cur_v - hdr_offs[idx]
                pak_buf += struct.pack(
                    ">8I", e.ext_key, doff, len(e.payload),
                    e.name_key, e.full_key, e.unk14, e.unk18, e.flags
                )
                if e.flags & 0x20:
                    pak_buf += e.name_raw
                data_buf += e.payload
                data_buf += e.post_pad
                cur_v += len(e.payload) + len(e.post_pad)
            pak_buf += pak.toc_pad
            return bytes(pak_buf), bytes(data_buf)
        else:
            toc_buf = bytearray()
            data_buf = bytearray()
            cur_v = toc_end + len(pak.toc_pad)
            for idx, e in enumerate(pak.entries):
                doff = cur_v - hdr_offs[idx]
                toc_buf += struct.pack(
                    ">8I", e.ext_key, doff, len(e.payload),
                    e.name_key, e.full_key, e.unk14, e.unk18, e.flags
                )
                if e.flags & 0x20:
                    toc_buf += e.name_raw
                data_buf += e.payload
                data_buf += e.post_pad
                cur_v += len(e.payload) + len(e.post_pad)
            return bytes(toc_buf + pak.toc_pad + data_buf), None
    else:
        # Repack mode (standalone .pak with aligned payloads)
        if pak.is_split:
            raise NotImplementedError("Repack mode currently targets standalone .pak archives")
        align = repack_align
        toc_aligned = (toc_end + align - 1) & ~(align - 1)
        toc_pad = bytes([0xCD] * (toc_aligned - toc_end))

        toc_buf = bytearray()
        data_buf = bytearray()
        cur_v = toc_aligned

        for idx, e in enumerate(pak.entries):
            if e.is_last:
                # Last sentinel entry ("last", 4 bytes 0xABABABAB) sits immediately after
                # previous entry's payload (16-byte aligned), followed by 0xAB/0xCD to 4 KiB
                rem16 = cur_v & 0xF
                if rem16:
                    pad_pre = 16 - rem16
                    data_buf += bytes([0xCD] * pad_pre)
                    cur_v += pad_pre
                doff = cur_v - hdr_offs[idx]
                toc_buf += struct.pack(
                    ">8I", e.ext_key, doff, len(e.payload),
                    e.name_key, e.full_key, e.unk14, e.unk18, e.flags
                )
                if e.flags & 0x20:
                    toc_buf += e.name_raw
                data_buf += e.payload
                cur_v += len(e.payload)
                # Pad total archive size to 4096 multiple with 0xCD (preserving vanilla 0xAB/0xCD pattern)
                final_v = (cur_v + align - 1) & ~(align - 1)
                if final_v > cur_v:
                    # Vanilla z_hoped pads last entry with 0xAB up to 0xF2E8C4 + 0xAB*... then 0xCD
                    data_buf += bytes([0xCD] * (final_v - cur_v))
                    cur_v = final_v
            else:
                # Align normal entries to `align` (4 KiB) if original was 4 KiB aligned,
                # else preserve original 16-byte alignment
                entry_align = align if (e.abs_off & (align - 1)) == 0 else 16
                rem = cur_v & (entry_align - 1)
                if rem:
                    pad_pre = entry_align - rem
                    data_buf += bytes([0xCD] * pad_pre)
                    cur_v += pad_pre
                doff = cur_v - hdr_offs[idx]
                toc_buf += struct.pack(
                    ">8I", e.ext_key, doff, len(e.payload),
                    e.name_key, e.full_key, e.unk14, e.unk18, e.flags
                )
                if e.flags & 0x20:
                    toc_buf += e.name_raw
                data_buf += e.payload
                cur_v += len(e.payload)
                # If next entry is NOT `last` and next entry wants alignment, it will pad before itself

        out = bytes(toc_buf + toc_pad + data_buf)
        assert len(out) % align == 0, f"Repacked PAK size {len(out)} not multiple of {align}"
        return out, None


# =============================================================================
# 4. External Size Table: data/compress.toc.xen ("TOC1")
# =============================================================================

@dataclass
class CompressTocEntry:
    offset: int       # byte offset in compress.toc.xen
    csum: int
    decomp_size: int
    comp_size: int
    flags: int


def parse_compress_toc(raw: bytes) -> Tuple[int, int, List[CompressTocEntry]]:
    magic, count, table_off = struct.unpack_from(">4sII", raw, 0)
    if magic != b"TOC1":
        raise ValueError(f"Expected TOC1 magic, got {magic!r}")
    entries: List[CompressTocEntry] = []
    for i in range(count):
        off = table_off + i * 16
        csum, dsz, csz, fl = struct.unpack_from(">4I", raw, off)
        entries.append(CompressTocEntry(off, csum, dsz, csz, fl))
    return count, table_off, entries


def patch_compress_toc(raw: bytes, updates: Sequence[Tuple[int, int, int]]) -> Tuple[bytes, List[dict]]:
    """
    Patch (csum, new_decomp_size, new_comp_size) in-place inside compress.toc.xen.
    Returns (patched_bytes, audit_log).
    """
    _, _, entries = parse_compress_toc(raw)
    by_csum = {e.csum: e for e in entries}
    buf = bytearray(raw)
    log: List[dict] = []
    for csum, new_decomp, new_comp in updates:
        if csum not in by_csum:
            raise KeyError(f"Checksum 0x{csum:08X} not found in compress.toc.xen")
        e = by_csum[csum]
        struct.pack_into(">II", buf, e.offset + 4, new_decomp, new_comp)
        log.append({
            "csum": f"0x{csum:08X}",
            "toc_offset": f"0x{e.offset:05X}",
            "old_decomp": e.decomp_size,
            "new_decomp": new_decomp,
            "old_comp": e.comp_size,
            "new_comp": new_comp,
        })
    return bytes(buf), log


# =============================================================================
# 5. DEC3N (10-10-10-2 signed, LSB-first) Normal/Tangent Packing
# =============================================================================

def pack_dec3n_lsb(x: float, y: float, z: float) -> int:
    def q10(v: float) -> int:
        iv = int(round(max(-1.0, min(1.0, v)) * 511.0))
        iv = max(-511, min(511, iv))
        return iv & 0x3FF
    return q10(x) | (q10(y) << 10) | (q10(z) << 20)


def unpack_dec3n_lsb(word: int) -> Tuple[float, float, float]:
    def u10(v: int) -> float:
        v &= 0x3FF
        if v >= 512:
            v -= 1024
        return v / 511.0
    return (u10(word), u10(word >> 10), u10(word >> 20))


# =============================================================================
# 6. .skin.xen Parser, Round-Trip Serializer, and Template-Based Builder
# =============================================================================

@dataclass
class SkinVertex:
    pos: Tuple[float, float, float]
    w1: int          # u16 (0..65535)
    w0: int          # u16 (0..65535)
    normal_raw: int  # DEC3N u32
    tangent_raw: int # DEC3N u32
    pad0: int = 0xBAADF00D
    pad1: int = 0xBAADF00D


@dataclass
class SkinVertChunk:
    bones: Tuple[int, int, int, int]
    pad0: int
    pad1: int
    verts: List[SkinVertex]


@dataclass
class SkinMesh:
    raw_header: bytearray  # 128 B sMesh record
    uv_hdr20: bytes        # 20 B D3DVertexBuffer placeholder
    uv_data: bytes         # vert_count * uv_stride
    uv_face_gap: bytes     # gap between uv_end and face_off (0 B in vanilla)
    face_hdr20: bytes      # 20 B D3DIndexBuffer placeholder
    indices: List[int]     # u16 triangle strip indices
    face_vert_gap: bytes   # padding between face_end and 4 KiB-aligned vert_off
    vert_hdr20: bytes      # 20 B (4x 0xCAFEBAB4 + 0)
    c0: int
    c1: int
    c2: int
    chunks: List[SkinVertChunk]
    post_vert_gap: bytes = b""

    @property
    def mat_csum(self) -> int:
        return struct.unpack_from(">I", self.raw_header, 0x14)[0]

    @property
    def face_count(self) -> int:
        return struct.unpack_from(">H", self.raw_header, 0x20)[0]

    @property
    def vert_count(self) -> int:
        return struct.unpack_from(">H", self.raw_header, 0x22)[0]

    @property
    def uv_stride(self) -> int:
        return self.raw_header[0x6E]


@dataclass
class SkinXen:
    dq_rel: int
    header_magic_words: Tuple[int, ...]  # 7 x 0xFAAABACA
    mat_ver: int
    mat_hdr_sz: int
    mat_tail: Tuple[int, int]            # (0x10, 0xFFFFFFFF)
    materials: List[bytes]               # each 476 B
    babe_pad: bytes                      # pad_len bytes after 0xBABEFACE + u32 pad_len
    scene_header: bytearray              # 160 B (0xA0)
    sectors: bytes                       # sector_count * 64 B
    sector_infos: bytes                  # sector_count * 112 B
    scene_pad32: bytes                   # 32 B
    meshes: List[SkinMesh]
    arr1_raw: bytes                      # mesh_cnt * 4 B (0xEAEAEAEA)
    mesh_indices: List[int]              # mesh_cnt * u32
    pre_uv_gap: bytes                    # padding between mesh_indices and mesh[0].uv_off
    disqualifiers: bytes                 # 16 B trailer at file end


def parse_skin_xen(raw: bytes) -> SkinXen:
    dq_rel = struct.unpack_from(">I", raw, 0)[0]
    hdr_words = struct.unpack_from(">7I", raw, 4)
    mat_ver, mat_hdr_sz, mat_cnt, mat_sz, mat_u10, mat_ffff = struct.unpack_from(">BBHIII", raw, 0x20)
    if mat_sz != 16 + mat_cnt * 476:
        raise ValueError(f"Unexpected mat_sz {mat_sz} for mat_cnt={mat_cnt}")
    materials = [raw[0x30 + i * 476 : 0x30 + (i + 1) * 476] for i in range(mat_cnt)]

    babe_off = 0x20 + mat_sz
    babe, pad_len = struct.unpack_from(">II", raw, babe_off)
    if babe != 0xBABEFACE:
        raise ValueError(f"Expected 0xBABEFACE at 0x{babe_off:X}, got 0x{babe:08X}")
    babe_pad = raw[babe_off + 8 : babe_off + 8 + pad_len]
    ss = babe_off + 8 + pad_len

    scene_header = bytearray(raw[ss : ss + 0xA0])
    off_mesh_idx, mesh_cnt = struct.unpack_from(">2I", scene_header, 0x1C)
    sec_cnt, off_sec, off_sec_info, _, off_pad, off_mesh = struct.unpack_from(">6I", scene_header, 0x78)

    sectors = raw[ss + off_sec : ss + off_sec_info]
    sector_infos = raw[ss + off_sec_info : ss + off_pad]
    scene_pad32 = raw[ss + off_pad : ss + off_mesh]

    arr1_off = off_mesh + mesh_cnt * 128
    arr1_raw = raw[ss + arr1_off : ss + off_mesh_idx]
    mesh_indices = list(struct.unpack_from(f">{mesh_cnt}I", raw, ss + off_mesh_idx))

    dq_abs = dq_rel + 32
    disqualifiers = raw[dq_abs:]

    first_uv_off = struct.unpack_from(">I", raw, ss + off_mesh + 0x50)[0]
    pre_uv_gap = raw[ss + off_mesh_idx + mesh_cnt * 4 : ss + first_uv_off]

    meshes: List[SkinMesh] = []
    for m in range(mesh_cnt):
        mo = ss + off_mesh + m * 128
        mh = bytearray(raw[mo : mo + 128])
        fcnt, vcnt = struct.unpack_from(">2H", mh, 0x20)
        uv_off = struct.unpack_from(">I", mh, 0x50)[0]
        uv_len = struct.unpack_from(">I", mh, 0x5C)[0]
        face_off = struct.unpack_from(">I", mh, 0x70)[0]
        vert_off = struct.unpack_from(">i", mh, 0x74)[0]

        uv_abs = ss + uv_off
        uv_hdr20 = raw[uv_abs : uv_abs + 20]
        uv_data = raw[uv_abs + 20 : uv_abs + 20 + uv_len]
        uv_end = uv_off + 20 + uv_len
        uv_face_gap = raw[ss + uv_end : ss + face_off]

        face_abs = ss + face_off
        face_hdr20 = raw[face_abs : face_abs + 20]
        indices = list(struct.unpack_from(f">{fcnt}H", raw, face_abs + 20))
        face_end = face_off + 20 + fcnt * 2
        face_vert_gap = raw[ss + face_end : ss + vert_off]

        v_abs = ss + vert_off
        vert_hdr20 = raw[v_abs : v_abs + 20]
        c0, c1, c2 = struct.unpack_from(">3I", raw, v_abs + 20)
        pos = v_abs + 32
        chunks: List[SkinVertChunk] = []
        for _ in range(c0 + c1 + c2):
            cvc, b0, b1, b2, b3, p0, p1 = struct.unpack_from(">IBBBBII", raw, pos)
            pos += 16
            verts: List[SkinVertex] = []
            for _ in range(cvc):
                x, y, z, w1, w0, nrm, tan, vp0, vp1 = struct.unpack_from(">3fHHIIII", raw, pos)
                verts.append(SkinVertex((x, y, z), w1, w0, nrm, tan, vp0, vp1))
                pos += 32
            chunks.append(SkinVertChunk((b0, b1, b2, b3), p0, p1, verts))

        if m + 1 < mesh_cnt:
            next_uv_off = struct.unpack_from(">I", raw, ss + off_mesh + (m + 1) * 128 + 0x50)[0]
            post_vert_gap = raw[pos : ss + next_uv_off]
        else:
            post_vert_gap = raw[pos : dq_abs]

        meshes.append(SkinMesh(
            raw_header=mh,
            uv_hdr20=uv_hdr20,
            uv_data=uv_data,
            uv_face_gap=uv_face_gap,
            face_hdr20=face_hdr20,
            indices=indices,
            face_vert_gap=face_vert_gap,
            vert_hdr20=vert_hdr20,
            c0=c0, c1=c1, c2=c2,
            chunks=chunks,
            post_vert_gap=post_vert_gap,
        ))

    return SkinXen(
        dq_rel=dq_rel,
        header_magic_words=hdr_words,
        mat_ver=mat_ver,
        mat_hdr_sz=mat_hdr_sz,
        mat_tail=(mat_u10, mat_ffff),
        materials=materials,
        babe_pad=babe_pad,
        scene_header=scene_header,
        sectors=sectors,
        sector_infos=sector_infos,
        scene_pad32=scene_pad32,
        meshes=meshes,
        arr1_raw=arr1_raw,
        mesh_indices=mesh_indices,
        pre_uv_gap=pre_uv_gap,
        disqualifiers=disqualifiers,
    )


def serialize_skin_xen(skin: SkinXen) -> bytes:
    out = bytearray()
    mat_cnt = len(skin.materials)
    mat_sz = 16 + mat_cnt * 476

    # Placeholder 32-byte file header (dq_rel patched at end)
    out += struct.pack(">I7I", 0, *skin.header_magic_words)
    # Material table
    out += struct.pack(">BBHIII", skin.mat_ver, skin.mat_hdr_sz, mat_cnt, mat_sz, skin.mat_tail[0], skin.mat_tail[1])
    for mbytes in skin.materials:
        assert len(mbytes) == 476
        out += mbytes
    # BABEFACE + pad
    out += struct.pack(">II", 0xBABEFACE, len(skin.babe_pad))
    out += skin.babe_pad

    ss = len(out)
    # Scene header (160 B), patched with exact offsets
    sh = bytearray(skin.scene_header)
    off_sec = len(sh)
    off_sec_info = off_sec + len(skin.sectors)
    off_pad = off_sec_info + len(skin.sector_infos)
    off_mesh = off_pad + len(skin.scene_pad32)
    mesh_cnt = len(skin.meshes)
    off_arr1 = off_mesh + mesh_cnt * 128
    off_mesh_idx = off_arr1 + len(skin.arr1_raw)

    struct.pack_into(">I", sh, 0x1C, off_mesh_idx)
    struct.pack_into(">I", sh, 0x20, mesh_cnt)
    struct.pack_into(">I", sh, 0x30, mesh_cnt)
    struct.pack_into(">I", sh, 0x7C, off_sec)
    struct.pack_into(">I", sh, 0x80, off_sec_info)
    struct.pack_into(">I", sh, 0x88, off_pad)
    struct.pack_into(">I", sh, 0x8C, off_mesh)
    struct.pack_into(">H", sh, 0x98, mesh_cnt)
    struct.pack_into(">I", sh, 0x9C, off_arr1)

    # Assemble per-mesh data buffers first so we know exact offsets
    mesh_headers = [bytearray(m.raw_header) for m in skin.meshes]
    data_start_rel = off_mesh_idx + mesh_cnt * 4 + len(skin.pre_uv_gap)
    mesh_data_buf = bytearray()
    cur_rel = data_start_rel

    for i, m in enumerate(skin.meshes):
        uv_off = cur_rel
        mesh_data_buf += m.uv_hdr20
        mesh_data_buf += m.uv_data
        mesh_data_buf += m.uv_face_gap
        cur_rel += len(m.uv_hdr20) + len(m.uv_data) + len(m.uv_face_gap)

        face_off = cur_rel
        mesh_data_buf += m.face_hdr20
        if m.indices:
            mesh_data_buf += struct.pack(f">{len(m.indices)}H", *m.indices)
        mesh_data_buf += m.face_vert_gap
        cur_rel += len(m.face_hdr20) + len(m.indices) * 2 + len(m.face_vert_gap)

        vert_off = cur_rel
        mesh_data_buf += m.vert_hdr20
        mesh_data_buf += struct.pack(">3I", m.c0, m.c1, m.c2)
        for ch in m.chunks:
            mesh_data_buf += struct.pack(
                ">IBBBBII", len(ch.verts), ch.bones[0], ch.bones[1], ch.bones[2], ch.bones[3], ch.pad0, ch.pad1
            )
            for v in ch.verts:
                mesh_data_buf += struct.pack(
                    ">3fHHIIII",
                    v.pos[0], v.pos[1], v.pos[2],
                    v.w1, v.w0,
                    v.normal_raw, v.tangent_raw,
                    v.pad0, v.pad1,
                )
        mesh_data_buf += m.post_vert_gap
        cur_rel = data_start_rel + len(mesh_data_buf)

        struct.pack_into(">I", mesh_headers[i], 0x50, uv_off)
        struct.pack_into(">I", mesh_headers[i], 0x5C, len(m.uv_data))
        struct.pack_into(">I", mesh_headers[i], 0x70, face_off)
        struct.pack_into(">i", mesh_headers[i], 0x74, vert_off)

    # Compute dq_rel = dq_abs - 32
    dq_abs = ss + data_start_rel + len(mesh_data_buf)
    dq_rel = dq_abs - 32
    struct.pack_into(">I", out, 0, dq_rel)
    struct.pack_into(">I", sh, 0x10, dq_rel)

    out += sh
    out += skin.sectors
    out += skin.sector_infos
    out += skin.scene_pad32
    for mh in mesh_headers:
        out += mh
    out += skin.arr1_raw
    if skin.mesh_indices:
        out += struct.pack(f">{len(skin.mesh_indices)}I", *skin.mesh_indices)
    out += skin.pre_uv_gap
    out += mesh_data_buf
    out += skin.disqualifiers
    return bytes(out)


# =============================================================================
# 7. Xenos Tiling + .tex.xen Parser/Serializer + DXT1/DXT5/BC5 Codecs
# =============================================================================

SUB_TILE_BLOCK_OFFSET = 32

XENON_FMT_ARGB8888 = 6
XENON_FMT_DXT1 = 18
XENON_FMT_DXT5 = 20
XENON_FMT_DXN = 49


def xenos_block_bytes(fmt: int) -> int:
    if fmt == XENON_FMT_ARGB8888:
        return 4
    if fmt == XENON_FMT_DXT1:
        return 8
    if fmt in (XENON_FMT_DXT5, XENON_FMT_DXN):
        return 16
    raise ValueError(f"Unsupported Xenos texture format {fmt}")


def xenos_is_sub_macro_tile(w: int, h: int) -> bool:
    return w < 32 or h < 32


def xenos_surface_byte_offset(w: int, h: int, block_bytes: int) -> int:
    return SUB_TILE_BLOCK_OFFSET * block_bytes if xenos_is_sub_macro_tile(w, h) else 0


def xenos_tiled_block_index(bx: int, by: int, blocks_x: int, log2_bb: int) -> int:
    aligned_w = (blocks_x + 31) & ~31
    macro = ((bx >> 5) + (by >> 5) * (aligned_w >> 5)) << (log2_bb + 7)
    micro = ((bx & 7) + ((by & 0xE) << 2)) << log2_bb
    offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((by & 1) << 4)
    addr = (
        ((offset & ~0x1FF) << 3)
        + ((by & 16) << 7)
        + ((offset & 0x1C0) << 2)
        + ((((by & 8) >> 2) + (bx >> 3) & 3) << 6)
        + (offset & 0x3F)
    )
    return addr >> log2_bb


def _swap_block_into(src: bytes, src_off: int, dst: bytearray, dst_off: int, unit_bytes: int, swap_w: int) -> None:
    if swap_w == 2:
        for i in range(0, unit_bytes, 2):
            dst[dst_off + i] = src[src_off + i + 1]
            dst[dst_off + i + 1] = src[src_off + i]
    elif swap_w == 4:
        for i in range(0, unit_bytes, 4):
            dst[dst_off + i] = src[src_off + i + 3]
            dst[dst_off + i + 1] = src[src_off + i + 2]
            dst[dst_off + i + 2] = src[src_off + i + 1]
            dst[dst_off + i + 3] = src[src_off + i]
    else:
        dst[dst_off : dst_off + unit_bytes] = src[src_off : src_off + unit_bytes]


def xenos_untile_units(
    tiled: bytes,
    units_x: int,
    units_y: int,
    unit_bytes: int,
    swap_w: int,
    source_base_offset: int = 0,
    wrap_at_end: bool = True,
) -> bytes:
    log2_ub = int(math.log2(unit_bytes))
    tlen = len(tiled)
    out = bytearray(units_x * units_y * unit_bytes)
    for by in range(units_y):
        for bx in range(units_x):
            src = source_base_offset + xenos_tiled_block_index(bx, by, units_x, log2_ub) * unit_bytes
            if wrap_at_end and src >= tlen:
                src %= tlen
            dst = (by * units_x + bx) * unit_bytes
            _swap_block_into(tiled, src, out, dst, unit_bytes, swap_w)
    return bytes(out)


def xenos_tile_units(
    linear: bytes,
    units_x: int,
    units_y: int,
    unit_bytes: int,
    swap_w: int,
    alloc_size: int,
    source_base_offset: int = 0,
    wrap_at_end: bool = True,
    base_buf: Optional[bytes] = None,
) -> bytes:
    """
    Exact inverse of `xenos_untile_units`: tiles linear blocks into a Xenos-tiled
    buffer of length `alloc_size` with endian byte-swap `swap_w`.
    If `base_buf` is provided (same length as `alloc_size`), unused macro-tile
    padding bytes are initialized from `base_buf` (for Gate G4 round-trip).
    """
    log2_ub = int(math.log2(unit_bytes))
    out = bytearray(base_buf) if base_buf is not None else bytearray(alloc_size)
    if len(out) != alloc_size:
        raise ValueError(f"base_buf length {len(out)} != alloc_size {alloc_size}")
    for by in range(units_y):
        for bx in range(units_x):
            dst = source_base_offset + xenos_tiled_block_index(bx, by, units_x, log2_ub) * unit_bytes
            if wrap_at_end and dst >= alloc_size:
                dst %= alloc_size
            src = (by * units_x + bx) * unit_bytes
            _swap_block_into(linear, src, out, dst, unit_bytes, swap_w)
    return bytes(out)


def xenos_mip_slices(width: int, height: int, mips: int, fmt: int, alloc_size: int) -> List[Tuple[int, int, int, int]]:
    """
    Compute (mip_w, mip_h, mip_byte_offset, mip_alloc_size) for each mip level
    in a THAW Xenon texture allocation.
    Verified on Cut_NSN_Mindy_Torso (256x256 DXT5, 3 mips, alloc=0x18000):
      mip0: 256x256 @ +0x00000 len 0x10000 (64x64 blocks)
      mip1: 128x128 @ +0x10000 len 0x04000 (32x32 blocks)
      mip2:  64x 64 @ +0x14000 len 0x04000 (16x16 blocks in 32x32 macro-tile)
    """
    bb = xenos_block_bytes(fmt)
    uncomp = (bb == 4)
    slices: List[Tuple[int, int, int, int]] = []
    cur = 0
    mw, mh = width, height
    for lvl in range(mips):
        ux = mw if uncomp else max(1, (mw + 3) // 4)
        uy = mh if uncomp else max(1, (mh + 3) // 4)
        # Xenos tiles align width & height to 32-unit macro-tiles for mip allocations
        aw = (ux + 31) & ~31
        ah = (uy + 31) & ~31
        lvl_sz = aw * ah * bb
        if lvl == 0 and mips == 1:
            lvl_sz = alloc_size
        elif cur + lvl_sz > alloc_size:
            lvl_sz = alloc_size - cur
        slices.append((mw, mh, cur, lvl_sz))
        cur += lvl_sz
        mw = max(1, mw >> 1)
        mh = max(1, mh >> 1)
    return slices


@dataclass
class TexEntry:
    rec32: bytearray     # 32 B record
    aux40: bytearray     # 40 B auxiliary descriptor (last 24 B = Xenos GPU fetch constant)
    payload: bytes       # raw 4 KiB-aligned tiled bytes

    @property
    def csum(self) -> int:
        return struct.unpack_from(">I", self.rec32, 4)[0]

    @property
    def width(self) -> int:
        return struct.unpack_from(">H", self.rec32, 8)[0]

    @property
    def height(self) -> int:
        return struct.unpack_from(">H", self.rec32, 10)[0]

    @property
    def mips(self) -> int:
        return self.rec32[16]

    @property
    def alloc_size(self) -> int:
        return struct.unpack_from(">I", self.rec32, 24)[0]

    @property
    def data_offset(self) -> int:
        return struct.unpack_from(">I", self.rec32, 28)[0]

    @property
    def fetch_dw1(self) -> int:
        return struct.unpack_from(">I", self.aux40, 20)[0]

    @property
    def xenos_format(self) -> int:
        return self.fetch_dw1 & 0x3F

    @property
    def endian_mode(self) -> int:
        return (self.fetch_dw1 >> 6) & 3

    @property
    def swap_width(self) -> int:
        return {1: 2, 2: 4}.get(self.endian_mode, 0)


@dataclass
class TexXen:
    platform: int
    hdr_sz: int
    spare_word: int
    pre_table_fill: bytes   # 0xEF filler between 0x1C and table_off
    pre_data_pad: bytes     # bytes between data_start and first texture payload offset
    entries: List[TexEntry]


def parse_tex_xen(raw: bytes) -> TexXen:
    magic, plat, hdr_sz, count, table_off, data_start, ffff, spare, hdr_echo = struct.unpack_from(
        ">IBBHIIIII", raw, 0
    )
    if magic != 0xFACECAA7 or plat != 1 or hdr_sz != 0x1C or ffff != 0xFFFFFFFF or hdr_echo != 0x1C:
        raise ValueError(f"Invalid THAW Xenon .tex.xen header: magic=0x{magic:08X} plat={plat}")
    pre_table_fill = raw[hdr_sz:table_off]
    aux_base = table_off + count * 32
    if aux_base + count * 40 != data_start:
        raise ValueError(f"Unexpected data_start 0x{data_start:X} != 0x{aux_base + count*40:X}")

    recs = [bytearray(raw[table_off + i * 32 : table_off + (i + 1) * 32]) for i in range(count)]
    auxs = [bytearray(raw[aux_base + i * 40 : aux_base + (i + 1) * 40]) for i in range(count)]

    first_data_off = min((struct.unpack_from(">I", r, 28)[0] for r in recs), default=len(raw))
    pre_data_pad = raw[data_start:first_data_off]

    entries: List[TexEntry] = []
    for i in range(count):
        doff = struct.unpack_from(">I", recs[i], 28)[0]
        # Compute exact allocation boundary (next greater offset or EOF)
        end = len(raw)
        for j in range(count):
            if j == i:
                continue
            other = struct.unpack_from(">I", recs[j], 28)[0]
            if other > doff and other < end:
                end = other
        payload = raw[doff:end]
        entries.append(TexEntry(recs[i], auxs[i], payload))

    return TexXen(
        platform=plat,
        hdr_sz=hdr_sz,
        spare_word=spare,
        pre_table_fill=pre_table_fill,
        pre_data_pad=pre_data_pad,
        entries=entries,
    )


def serialize_tex_xen(tex: TexXen) -> bytes:
    count = len(tex.entries)
    table_off = tex.hdr_sz + len(tex.pre_table_fill)
    aux_base = table_off + count * 32
    data_start = aux_base + count * 40
    first_data_off = data_start + len(tex.pre_data_pad)
    if (first_data_off & 0xFFF) != 0:
        raise ValueError(f"First texture data offset 0x{first_data_off:X} is not 4 KiB aligned")

    out = bytearray()
    out += struct.pack(
        ">IBBHIIIII",
        0xFACECAA7,
        tex.platform,
        tex.hdr_sz,
        count,
        table_off,
        data_start,
        0xFFFFFFFF,
        tex.spare_word,
        tex.hdr_sz,
    )
    out += tex.pre_table_fill

    cur_data_off = first_data_off
    recs_out = bytearray()
    auxs_out = bytearray()
    data_out = bytearray()

    for i, e in enumerate(tex.entries):
        if (len(e.payload) & 0xFFF) != 0:
            raise ValueError(f"Texture {i} payload length {len(e.payload)} not 4 KiB aligned")
        rec = bytearray(e.rec32)
        struct.pack_into(">I", rec, 20, aux_base + i * 40)
        struct.pack_into(">I", rec, 24, len(e.payload))
        struct.pack_into(">I", rec, 28, cur_data_off)
        recs_out += rec
        auxs_out += e.aux40
        data_out += e.payload
        cur_data_off += len(e.payload)

    out += recs_out
    out += auxs_out
    out += tex.pre_data_pad
    out += data_out
    return bytes(out)


# =============================================================================
# 8. DXT5 / DXT1 Decoders & High-Quality DXT5 Encoder
# =============================================================================

def _rgb565_to_rgb888(c: int) -> Tuple[int, int, int]:
    r = ((c >> 11) & 31)
    g = ((c >> 5) & 63)
    b = (c & 31)
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def _rgb888_to_rgb565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def flip_rgba_rows(rgba: bytes, width: int, height: int) -> bytes:
    stride = width * 4
    out = bytearray(len(rgba))
    for y in range(height):
        src = y * stride
        dst = (height - 1 - y) * stride
        out[dst : dst + stride] = rgba[src : src + stride]
    return bytes(out)


def decode_dxt5_rgba(linear: bytes, width: int, height: int) -> bytes:
    bx_cnt = max(1, (width + 3) // 4)
    by_cnt = max(1, (height + 3) // 4)
    out = bytearray(width * height * 4)
    for by in range(by_cnt):
        for bx in range(bx_cnt):
            off = (by * bx_cnt + bx) * 16
            a0, a1 = linear[off], linear[off + 1]
            abits = int.from_bytes(linear[off + 2 : off + 8], "little")
            alphas = [a0, a1]
            if a0 > a1:
                for k in range(1, 7):
                    alphas.append(((7 - k) * a0 + k * a1) // 7)
            else:
                for k in range(1, 5):
                    alphas.append(((5 - k) * a0 + k * a1) // 5)
                alphas.extend([0, 255])

            c0, c1, cbits = struct.unpack_from("<HHI", linear, off + 8)
            p0 = _rgb565_to_rgb888(c0)
            p1 = _rgb565_to_rgb888(c1)
            cols = [
                p0,
                p1,
                ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3, (2 * p0[2] + p1[2]) // 3),
                ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3, (p0[2] + 2 * p1[2]) // 3),
            ]
            for py in range(4):
                y = by * 4 + py
                if y >= height:
                    continue
                for px in range(4):
                    x = bx * 4 + px
                    if x >= width:
                        continue
                    idx = py * 4 + px
                    a = alphas[(abits >> (3 * idx)) & 7]
                    r, g, b = cols[(cbits >> (2 * idx)) & 3]
                    di = (y * width + x) * 4
                    out[di] = r
                    out[di + 1] = g
                    out[di + 2] = b
                    out[di + 3] = a
    return bytes(out)


def encode_dxt5_rgba(rgba: bytes, width: int, height: int) -> bytes:
    """
    Encode linear RGBA8888 (row-major) into linear little-endian DXT5 (BC3) blocks.
    Uses principal-axis (bounding-box + diagonal covariance) endpoint fit per 4x4
    block, with full 8-level alpha interpolation when alpha varies.
    """
    bx_cnt = max(1, (width + 3) // 4)
    by_cnt = max(1, (height + 3) // 4)
    out = bytearray(bx_cnt * by_cnt * 16)

    for by in range(by_cnt):
        for bx in range(bx_cnt):
            pixels: List[Tuple[int, int, int, int]] = []
            for py in range(4):
                y = min(height - 1, by * 4 + py)
                row_off = y * width * 4
                for px in range(4):
                    x = min(width - 1, bx * 4 + px)
                    i = row_off + x * 4
                    pixels.append((rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]))

            # --- Alpha block (8 bytes) ---
            amin = min(p[3] for p in pixels)
            amax = max(p[3] for p in pixels)
            if amin == amax:
                a0, a1, abits = amax, amin, 0
            else:
                a0, a1 = amax, amin
                # 8-level palette (a0 > a1):
                # 0: a0, 1: a1, 2..7: (6..1)*a0 + (1..6)*a1 / 7
                pal_a = [a0, a1] + [((7 - k) * a0 + k * a1) // 7 for k in range(1, 7)]
                abits = 0
                for idx, p in enumerate(pixels):
                    a = p[3]
                    best_k = 0
                    best_d = abs(a - pal_a[0])
                    for k in range(1, 8):
                        d = abs(a - pal_a[k])
                        if d < best_d:
                            best_d = d
                            best_k = k
                    abits |= (best_k << (3 * idx))

            # --- Color block (8 bytes) ---
            # Compute bounding box + inset slightly for cleaner endpoint fit,
            # then project along principal diagonal of bounding box.
            min_r = min(p[0] for p in pixels)
            max_r = max(p[0] for p in pixels)
            min_g = min(p[1] for p in pixels)
            max_g = max(p[1] for p in pixels)
            min_b = min(p[2] for p in pixels)
            max_b = max(p[2] for p in pixels)

            # Find farthest pair along principal color axis (mean-centered covariance)
            mr = sum(p[0] for p in pixels) / 16.0
            mg = sum(p[1] for p in pixels) / 16.0
            mb = sum(p[2] for p in pixels) / 16.0
            ax = float(max_r - min_r)
            ay = float(max_g - min_g)
            az = float(max_b - min_b)
            # Determine sign of axis components using covariance with max-range channel
            if ax >= ay and ax >= az:
                s_xy = sum((p[0] - mr) * (p[1] - mg) for p in pixels)
                s_xz = sum((p[0] - mr) * (p[2] - mb) for p in pixels)
                if s_xy < 0:
                    ay = -ay
                if s_xz < 0:
                    az = -az
            elif ay >= az:
                s_yx = sum((p[1] - mg) * (p[0] - mr) for p in pixels)
                s_yz = sum((p[1] - mg) * (p[2] - mb) for p in pixels)
                if s_yx < 0:
                    ax = -ax
                if s_yz < 0:
                    az = -az
            else:
                s_zx = sum((p[2] - mb) * (p[0] - mr) for p in pixels)
                s_zy = sum((p[2] - mb) * (p[1] - mg) for p in pixels)
                if s_zx < 0:
                    ax = -ax
                if s_zy < 0:
                    ay = -ay

            if ax == 0.0 and ay == 0.0 and az == 0.0:
                c0 = _rgb888_to_rgb565(pixels[0][0], pixels[0][1], pixels[0][2])
                c1 = c0
                cbits = 0
            else:
                best_min_p = pixels[0]
                best_max_p = pixels[0]
                min_proj = 1e30
                max_proj = -1e30
                for p in pixels:
                    pr = p[0] * ax + p[1] * ay + p[2] * az
                    if pr < min_proj:
                        min_proj = pr
                        best_min_p = p
                    if pr > max_proj:
                        max_proj = pr
                        best_max_p = p
                c0 = _rgb888_to_rgb565(best_max_p[0], best_max_p[1], best_max_p[2])
                c1 = _rgb888_to_rgb565(best_min_p[0], best_min_p[1], best_min_p[2])
                if c0 < c1:
                    c0, c1 = c1, c0
                if c0 == c1:
                    cbits = 0
                else:
                    p0 = _rgb565_to_rgb888(c0)
                    p1 = _rgb565_to_rgb888(c1)
                    pal_c = [
                        p0,
                        p1,
                        ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3, (2 * p0[2] + p1[2]) // 3),
                        ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3, (p0[2] + 2 * p1[2]) // 3),
                    ]
                    cbits = 0
                    for idx, p in enumerate(pixels):
                        r, g, b = p[0], p[1], p[2]
                        best_k = 0
                        best_d = 1 << 30
                        for k in range(4):
                            dr = r - pal_c[k][0]
                            dg = g - pal_c[k][1]
                            db = b - pal_c[k][2]
                            # Perceptual weighted distance (Rec.601 approx)
                            d = 3 * dr * dr + 6 * dg * dg + db * db
                            if d < best_d:
                                best_d = d
                                best_k = k
                        cbits |= (best_k << (2 * idx))

            off = (by * bx_cnt + bx) * 16
            out[off] = a0
            out[off + 1] = a1
            out[off + 2 : off + 8] = abits.to_bytes(6, "little")
            struct.pack_into("<HHI", out, off + 8, c0, c1, cbits)

    return bytes(out)
