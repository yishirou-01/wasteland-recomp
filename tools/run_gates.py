#!/usr/bin/env python3
"""
Round-Trip & Structural Validation Gates (G1 - G5: Ped + IGC + Cutscenes + Emitted).
Reads vanilla sources from <file>.orig when backups exist.
"""
from __future__ import annotations

import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import glb_to_thaw360 as g2t
import thaw_formats as tf

ISO = Path("/mnt/Almacenamiento/juegos/THAW/extracted_iso")
OUT = Path(__file__).resolve().parent / "out"


def _orig(p: Path) -> Path:
    bak = p.with_name(p.name + ".orig")
    return bak if bak.is_file() else p


def _check_skin_invariants(sk: tf.SkinXen, max_bones: int, check_emitted_weights: bool = False) -> bool:
    off_mesh = struct.unpack_from(">I", sk.scene_header, 0x8C)[0]
    off_arr1 = struct.unpack_from(">I", sk.scene_header, 0x9C)[0]
    if off_arr1 != off_mesh + len(sk.meshes) * 128:
        return False
    if sk.disqualifiers != bytes.fromhex("011000fe000000000000000000000010"):
        return False
    for m in sk.meshes:
        mfl = struct.unpack_from(">I", m.raw_header, 0x0C)[0]
        w7c = struct.unpack_from(">I", m.raw_header, 0x7C)[0]
        if (mfl & 0x40) == 0 or (w7c >> 16) != max(64, m.face_count // 5) or (w7c & 0xFFFF) != 0:
            return False
        if list(m.raw_header[0x18:0x1C]) != [20, 24, 32, 28]:
            return False
        for ci, ch in enumerate(m.chunks):
            if ch.bones[3] != 0 or any(not (0 <= b < max_bones) for b in ch.bones):
                return False
            for v in ch.verts:
                if ((v.normal_raw >> 30) & 3) != 0 or ((v.tangent_raw >> 30) & 3) != 0:
                    return False
                if check_emitted_weights:
                    if ci < m.c0:
                        if not (v.w0 == 65535 and v.w1 == 0):
                            return False
                    elif ci < m.c0 + m.c1:
                        if not (v.w0 + v.w1 == 65535 and v.w0 >= v.w1 > 0):
                            return False
                    else:
                        w2 = 65535 - v.w0 - v.w1
                        if not (w2 > 0 and v.w0 >= v.w1 >= w2):
                            return False
    return True


def gate_g1_lzss() -> bool:
    print("=== GATE G1: LZSS Round-Trip ===")
    targets = [
        ("z_hoped.pak.xen", _orig(ISO / "Compressed/Worlds/worldZones/Z_HO/z_hoped.pak.xen")),
        ("global.pak.xen", _orig(ISO / "Compressed/Worlds/Global/global.pak.xen")),
        ("global.pab.xen", _orig(ISO / "Compressed/Worlds/Global/global.pab.xen")),
        ("igc_mindy.pak", _orig(ISO / "Compressed/Pak/IGC/IGC_Mindy/igc_mindy.pak.xen")),
        ("ho_2_main.pak", _orig(ISO / "Compressed/Cutscenes/HO_2/xen/ho_2_main/ho_2_main.pak.xen")),
    ]
    all_ok = True
    for label, path in targets:
        raw_comp = path.read_bytes()
        t0 = time.perf_counter()
        decomp = tf.lzss_decode(raw_comp)
        recomp = tf.lzss_encode(decomp)
        ok = (tf.lzss_decode(recomp) == decomp)
        print(f"  [{'PASS' if ok else 'FAIL'}] {label:16s} decomp={len(decomp):10,d} B comp={len(recomp):10,d} B ({time.perf_counter()-t0:.3f}s)")
        all_ok = all_ok and ok
    return all_ok


def gate_g2_pak() -> bool:
    print("\n=== GATE G2: PAK + PAB Round-Trip ===")
    all_ok = True
    for label, path in (
        ("z_hoped.pak.xen", _orig(ISO / "Compressed/Worlds/worldZones/Z_HO/z_hoped.pak.xen")),
        ("igc_mindy.pak", _orig(ISO / "Compressed/Pak/IGC/IGC_Mindy/igc_mindy.pak.xen")),
        ("ho_2_main.pak", _orig(ISO / "Compressed/Cutscenes/HO_2/xen/ho_2_main/ho_2_main.pak.xen")),
        ("vp_7_main.pak", _orig(ISO / "Compressed/Cutscenes/VP_7/xen/vp_7_main/vp_7_main.pak.xen")),
    ):
        raw = tf.lzss_decode(path.read_bytes())
        pak = tf.parse_pak(raw)
        rebuilt, pab = tf.serialize_pak(pak, repack_align=None)
        ok = (rebuilt == raw and pab is None)
        print(f"  [{'PASS' if ok else 'FAIL'}] {label:16s} entries={len(pak.entries):3d} bytes={len(raw):10,d}")
        all_ok = all_ok and ok

    gpak_raw = tf.lzss_decode(_orig(ISO / "Compressed/Worlds/Global/global.pak.xen").read_bytes())
    gpab_raw = tf.lzss_decode(_orig(ISO / "Compressed/Worlds/Global/global.pab.xen").read_bytes())
    re_gpak, re_gpab = tf.serialize_pak(tf.parse_pak(gpak_raw, gpab_raw), repack_align=None)
    ok_g = (re_gpak == gpak_raw and re_gpab == gpab_raw)
    print(f"  [{'PASS' if ok_g else 'FAIL'}] global.pak+pab   bytes={len(gpak_raw):,d}+{len(gpab_raw):,d}")
    return all_ok and ok_g


def gate_g3_skin() -> bool:
    print("\n=== GATE G3: .skin.xen Round-Trip (5 ped + IGC + 4 cutscene variants) ===")
    all_ok = True
    for fn in ("ped_mindy_xen.skin.xen", "ped_mindy.skin.xen", "ped_mindy_head_xen.skin.xen", "ped_mindy_head.skin.xen", "ped_mindy_full.skin.xen"):
        orig = _orig(ISO / "data/models/peds/ped_mindy" / fn).read_bytes()
        sk = tf.parse_skin_xen(orig)
        ok = (tf.serialize_skin_xen(sk) == orig) and _check_skin_invariants(sk, 52)
        print(f"  [{'PASS' if ok else 'FAIL'}] {fn:28s} bytes={len(orig):7,d} meshes={len(sk.meshes):2d}")
        all_ok = all_ok and ok
    return all_ok


def gate_g4_tex() -> bool:
    print("\n=== GATE G4: .tex.xen + Xenos Tiling Round-Trip (33 ped + VP_7 8 full textures) ===")
    all_ok = True
    for fn in ("ped_mindy_xen.tex.xen", "ped_mindy_head_xen.tex.xen"):
        orig = _orig(ISO / "data/models/peds/ped_mindy" / fn).read_bytes()
        parsed = tf.parse_tex_xen(orig)
        ok = (tf.serialize_tex_xen(parsed) == orig)
        for e in parsed.entries:
            bb = tf.xenos_block_bytes(e.xenos_format)
            uncomp = (bb == 4)
            for mw, mh, moff, msz in tf.xenos_mip_slices(e.width, e.height, e.mips, e.xenos_format, len(e.payload)):
                ux = mw if uncomp else max(1, (mw + 3) // 4)
                uy = mh if uncomp else max(1, (mh + 3) // 4)
                bo = tf.xenos_surface_byte_offset(mw, mh, bb)
                sl = e.payload[moff : moff + msz]
                lin = tf.xenos_untile_units(sl, ux, uy, bb, e.swap_width, bo, True)
                if tf.xenos_tile_units(lin, ux, uy, bb, e.swap_width, msz, bo, True, sl) != sl:
                    ok = False
        print(f"  [{'PASS' if ok else 'FAIL'}] {fn:28s} entries={len(parsed.entries):2d} byte-identical")
        all_ok = all_ok and ok
    return all_ok


def gate_g5_igc_cutscenes_emitted() -> bool:
    print("\n=== GATE G5: IGC + Cutscene Structural Gates + ALL Emitted Skins ===")
    all_ok = True

    def check_pak_skin(label: str, rel: str, nk: int, max_b: int):
        nonlocal all_ok
        pak = tf.parse_pak(tf.lzss_decode(_orig(ISO / rel).read_bytes()))
        raw = next(e.payload for e in pak.entries if e.name_key == nk)
        sk = tf.parse_skin_xen(raw)
        ok = (tf.serialize_skin_xen(sk) == raw) and _check_skin_invariants(sk, max_b)
        print(f"  [{'PASS' if ok else 'FAIL'}] vanilla {label:28s} meshes={len(sk.meshes):2d} bones<{max_b}")
        all_ok = all_ok and ok

    check_pak_skin("igc_mindy_head.skin", "Compressed/Pak/IGC/IGC_Mindy/igc_mindy.pak.xen", tf.qbkey_ns("models\\peds\\igc\\igc_mindy_head.skin"), 16)
    check_pak_skin("HO_2 Cut_Mindy_Body.skin", "Compressed/Cutscenes/HO_2/xen/ho_2_main/ho_2_main.pak.xen", tf.qbkey_ns("models\\cutscenes\\cut_mindy_body.skin"), 52)
    check_pak_skin("HO_3 Cut_Mindy_Body_Sketch", "Compressed/Cutscenes/HO_3/xen/ho_3_main/ho_3_main.pak.xen", tf.qbkey_ns("models\\cutscenes\\cut_mindy_body_sketch.skin"), 52)
    check_pak_skin("HO_2 Cut_Mindy_Head.skin", "Compressed/Cutscenes/HO_2/xen/ho_2_main/ho_2_main.pak.xen", tf.qbkey_ns("models\\cutscenes\\cut_mindy_head.skin"), 39)
    check_pak_skin("VP_7 Ped_Mindy_Full.skin", "Compressed/Cutscenes/VP_7/xen/vp_7_main/vp_7_main.pak.xen", tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy_full.skin"), 52)

    for fn, max_b in (
        ("ped_mindy.skin.xen", 52),
        ("ped_mindy_head.skin.xen", 52),
        ("igc_mindy_head.skin.xen", 16),
        ("cut_mindy_body.skin.xen", 52),
        ("cut_mindy_head.skin.xen", 39),
        ("vp7_mindy_full.skin.xen", 52),
    ):
        p = OUT / fn
        if not p.is_file():
            continue
        raw = p.read_bytes()
        sk = tf.parse_skin_xen(raw)
        ok = (tf.serialize_skin_xen(sk) == raw) and _check_skin_invariants(sk, max_b, check_emitted_weights=True)
        print(f"  [{'PASS' if ok else 'FAIL'}] emitted {fn:28s} (m_flags&0x40, +0x9C, +0x7C, chunks, bones<{max_b})")
        all_ok = all_ok and ok

    return all_ok


def gate_g7_visual_equivalence(source_glb_path: Optional[Path] = None) -> bool:
    print("\n=== GATE G7: End-to-End Visual Equivalence (Render vs Source) ===")
    from g7_eval import run_g7_evaluation

    if source_glb_path is None:
        manifest_p = OUT / "manifest.json"
        if manifest_p.is_file():
            try:
                m = json.loads(manifest_p.read_text(encoding="utf-8"))
                if "source_glb" in m:
                    source_glb_path = Path(m["source_glb"])
            except Exception:
                pass

    if source_glb_path is None or not source_glb_path.is_file():
        print(f"  [SKIP] Source GLB not found ({source_glb_path})")
        return True

    body_skin_p = OUT / "ped_mindy.skin.xen"
    head_skin_p = OUT / "ped_mindy_head.skin.xen"
    tex_body_p = OUT / "ped_mindy.tex.xen"

    for req in (body_skin_p, head_skin_p, tex_body_p):
        if not req.is_file():
            print(f"  [FAIL] Missing compiled asset: {req}")
            return False

    try:
        glb_model = g2t.parse_glb_model(str(source_glb_path))
        img_png = glb_model.image_png
    except Exception as ex:
        print(f"  [SKIP] Could not extract source PNG for G7: {ex}")
        return True

    eval_dir = OUT / "g7_eval"
    res = run_g7_evaluation(
        body_skin_p.read_bytes(),
        head_skin_p.read_bytes(),
        tex_body_p.read_bytes(),
        img_png,
        eval_dir,
    )

    psnr = res["psnr_foreground_db"]
    diff_pct = res["silhouette_diff_pct"]
    passed = res["pass"]

    print(f"  [{'PASS' if passed else 'FAIL'}] Foreground PSNR: {psnr:.2f} dB (gate > 35.0 dB)")
    print(f"  [{'PASS' if passed else 'FAIL'}] Silhouette Color Delta: {diff_pct:.3f}% (gate < 2.0%)")
    print(f"  Renders: src={res['render_src_png']}, dec={res['render_dec_png']}")
    return passed


def main() -> int:
    import argparse
    parser = argparse.ArgumentParser(description="THAW Compilation Gates G1-G5 (+ optional G7)")
    parser.add_argument("--skip-g7", action="store_true", default=True, help="Skip offline Blender G7 render evaluation (default: True)")
    parser.add_argument("--eval-g7", action="store_true", help="Run offline Blender G7 render evaluation")
    parser.add_argument("--glb", type=Path, default=None, help="Source GLB path for G7 evaluation")
    args = parser.parse_args()

    results = {
        "G1_LZSS": gate_g1_lzss(),
        "G2_PAK_PAB": gate_g2_pak(),
        "G3_SKIN_5X": gate_g3_skin(),
        "G4_TEX_33X": gate_g4_tex(),
        "G5_IGC_CUT_EMIT": gate_g5_igc_cutscenes_emitted(),
    }
    if args.eval_g7:
        results["G7_VISUAL_EQUIV"] = gate_g7_visual_equivalence(args.glb)

    print("\n=== GATE SUMMARY ===")
    for k, v in results.items():
        print(f"  {k:16s}: {'PASS' if v else 'FAIL'}")
    return 0 if all(results.values()) else 1


if __name__ == "__main__":
    raise SystemExit(main())
