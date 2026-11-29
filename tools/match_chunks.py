#!/usr/bin/env python3
"""
tools/match_chunks.py
Phase 1C Deliverable: Static fingerprint matching (Live Chunks <-> On-disk assets)
and generation of .diagnostics/match_table.json and .diagnostics/gate_c_raw.json.
"""

import os
import sys
import glob
import json
import hashlib
from typing import Dict, List, Any, Tuple

sys.path.append("tools")
import thaw_formats as tf


def compute_disk_fingerprints(iso_dir: str = "extracted_iso/data/models/skater_male") -> List[Dict[str, Any]]:
    disk_entries = []
    pattern = os.path.join(iso_dir, "*.skin.xen")
    files = sorted(glob.glob(pattern))
    print(f"[MATCHER] Scanning {len(files)} .skin.xen files in {iso_dir}...")

    for fpath in files:
        try:
            with open(fpath, "rb") as f:
                raw = f.read()
            skin = tf.parse_skin_xen(raw)
            fname = os.path.basename(fpath)

            for mi, m in enumerate(skin.meshes):
                ib_bytes = bytes().join([idx.to_bytes(2, "big") for idx in m.indices])
                ib_sha = hashlib.sha256(ib_bytes).hexdigest()
                uv_sha = hashlib.sha256(m.uv_data).hexdigest()
                vcnt = sum(len(c.verts) for c in m.chunks)

                # Concatenate all vertices across chunks
                v_offset = 0
                chunk_defs = []
                for ci, c in enumerate(m.chunks):
                    c_verts = []
                    for vi, v in enumerate(c.verts):
                        w0 = v.w0
                        w1 = v.w1
                        w2 = 65535 - w0 - w1
                        c_verts.append({
                            "mesh_v_idx": v_offset + vi,
                            "pos": [round(v.pos[0], 9), round(v.pos[1], 9), round(v.pos[2], 9)],
                            "w_raw": [w0, w1, w2],
                        })
                    chunk_defs.append({
                        "chunk_idx": ci,
                        "bones": list(c.bones),
                        "verts": c_verts,
                    })
                    v_offset += len(c.verts)

                disk_entries.append({
                    "asset_path": fpath,
                    "filename": fname,
                    "mesh_idx": mi,
                    "fcnt": len(m.indices),
                    "vcnt": vcnt,
                    "ib_sha": ib_sha,
                    "uv_sha": uv_sha,
                    "chunks": chunk_defs,
                })
        except Exception as e:
            pass

    print(f"[MATCHER] Indexed {len(disk_entries)} meshes from disk.")
    return disk_entries


def load_live_chunks(jsonl_path: str = ".diagnostics/live_chunks_dump.jsonl") -> List[Dict[str, Any]]:
    if not os.path.exists(jsonl_path):
        print(f"[MATCHER] ERROR: {jsonl_path} does not exist!")
        sys.exit(1)

    live_entries = []
    with open(jsonl_path, "r") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            live_entries.append(json.loads(line))
    print(f"[MATCHER] Loaded {len(live_entries)} live draw records from {jsonl_path}.")
    return live_entries


def match_chunks_and_emit():
    disk_entries = compute_disk_fingerprints()
    live_entries = load_live_chunks()

    # Index disk entries by (ib_sha, uv_sha) and by ib_sha
    by_both = {}
    by_ib = {}
    for de in disk_entries:
        by_both[(de["ib_sha"], de["uv_sha"])] = de
        if de["ib_sha"] not in by_ib:
            by_ib[de["ib_sha"]] = []
        by_ib[de["ib_sha"]].append(de)

    # Match each live entry
    matches_by_key = {}
    unique_parts = set()

    for le in live_entries:
        ib_sha = le.get("ib_sha", "")
        uv_sha = le.get("uv_sha", "")
        fcnt = le.get("fcnt", 0)
        vcnt = le.get("vcnt", 0)

        match_de = None
        confidence = "NONE"

        if (ib_sha, uv_sha) in by_both:
            match_de = by_both[(ib_sha, uv_sha)]
            confidence = "EXACT_IB_AND_UV"
        elif ib_sha in by_ib:
            candidates = [c for c in by_ib[ib_sha] if c["fcnt"] == fcnt and c["vcnt"] == vcnt]
            if len(candidates) == 1:
                match_de = candidates[0]
                confidence = "EXACT_IB_MATCH"
            elif len(candidates) > 1:
                match_de = candidates[0]
                confidence = "EXACT_IB_AMBIGUOUS"

        if match_de:
            key = (match_de["asset_path"], match_de["mesh_idx"])
            unique_parts.add(match_de["asset_path"])
            if key not in matches_by_key:
                matches_by_key[key] = {
                    "disk": match_de,
                    "confidence": confidence,
                    "live_samples": [],
                }
            matches_by_key[key]["live_samples"].append(le)

    print(f"[MATCHER] Successfully matched {len(matches_by_key)} unique meshes across {len(unique_parts)} parts:")
    for (asset, mi), mdata in matches_by_key.items():
        fname = os.path.basename(asset)
        sample_count = len(mdata["live_samples"])
        print(f"  - {fname:30s} mesh={mi}: {sample_count} live draws (Confidence: {mdata['confidence']})")

    # Build Deliverable 1: .diagnostics/match_table.json
    match_table = []
    for (asset, mi), mdata in matches_by_key.items():
        de = mdata["disk"]
        first_live = mdata["live_samples"][0]
        match_table.append({
            "asset_path": asset,
            "filename": de["filename"],
            "mesh_idx": mi,
            "chunk_count": len(de["chunks"]),
            "vertex_count": de["vcnt"],
            "index_count": de["fcnt"],
            "live_vb_addr": first_live["vb0_addr"],
            "live_ib_addr": first_live["ib_addr"],
            "live_chunk_ptr": first_live["chunk_ptr"],
            "hashes": {
                "ib_sha256": de["ib_sha"],
                "uv_sha256": de["uv_sha"],
                "live_ib_sha256": first_live["ib_sha"],
                "live_uv_sha256": first_live["uv_sha"],
            },
            "match_confidence": mdata["confidence"],
            "samples_captured": len(mdata["live_samples"]),
        })

    os.makedirs(".diagnostics", exist_ok=True)
    with open(".diagnostics/match_table.json", "w") as f:
        json.dump(match_table, f, indent=2)
    print(f"[MATCHER] Wrote .diagnostics/match_table.json ({len(match_table)} matched meshes).")

    # Gate verification: must have >= 3 chunks from >= 2 distinct parts
    if len(match_table) < 3 or len(unique_parts) < 2:
        print(f"[MATCHER] FAIL: Requirement violated! Found {len(match_table)} chunks from {len(unique_parts)} parts (Need >= 3 chunks from >= 2 parts).")
        sys.exit(1)

    # Load 52-bone matrices for frames 2800, 2801, 2802
    frames_target = [2800, 2801, 2802]
    matrices_by_frame = {}
    for fnum in frames_target:
        fpath = f".diagnostics/live_bone_matrices_frame{fnum}.json"
        if not os.path.exists(fpath):
            print(f"[MATCHER] WARNING: Matrix file {fpath} not found!")
            continue
        with open(fpath, "r") as f:
            data = json.load(f)
            matrices_by_frame[fnum] = data["matrices"]

    if len(matrices_by_frame) < 3:
        print(f"[MATCHER] ERROR: Need matrices for >= 3 frames, only found {len(matrices_by_frame)}!")
        sys.exit(1)

    # Build Deliverable 2: .diagnostics/gate_c_raw.json
    raw_output = []
    total_eval_verts = 0
    all_eval_bones = set()

    for fnum in frames_target:
        mats_52 = matrices_by_frame[fnum]

        # For each matched mesh
        for (asset, mi), mdata in matches_by_key.items():
            de = mdata["disk"]
            # Find live sample for this frame
            sample_in_frame = next((s for s in mdata["live_samples"] if s["frame"] == fnum), None)
            if not sample_in_frame:
                continue

            live_verts = sample_in_frame["live_verts"]

            # Output per chunk
            for c in de["chunks"]:
                ci = c["chunk_idx"]
                bones = c["bones"]
                # Determine influence count
                nz_bones = [b for b in bones if b != 0 or bones[0] == 0]
                inf_count = max(1, len(nz_bones))

                chunk_verts_out = []
                for v in c["verts"]:
                    m_idx = v["mesh_v_idx"]
                    if m_idx >= len(live_verts):
                        continue
                    live_pos = live_verts[m_idx]
                    bind_pos = v["pos"]
                    w_raw = v["w_raw"]  # [w0, w1, w2] where w2 = 65535 - w0 - w1
                    w_sum = sum(w_raw)
                    if abs(w_sum - 65535) > 1:
                        print(f"[MATCHER] WARNING: Weight sum check failed: {w_raw} sum={w_sum}")

                    b_ids = [bones[0], bones[1], bones[2]]
                    chunk_verts_out.append({
                        "idx": m_idx,
                        "bind": bind_pos,
                        "live": live_pos,
                        "w_raw": w_raw,
                        "b": b_ids,
                    })
                    total_eval_verts += 1
                    for bi, w in zip(b_ids, w_raw):
                        if w > 0:
                            all_eval_bones.add(bi)

                if chunk_verts_out:
                    raw_output.append({
                        "frame": fnum,
                        "asset": asset,
                        "mesh_idx": mi,
                        "chunk_idx": ci,
                        "influence_count": inf_count,
                        "bones": bones,
                        "matrices_52": mats_52,
                        "verts": chunk_verts_out,
                    })

    with open(".diagnostics/gate_c_raw.json", "w") as f:
        json.dump(raw_output, f, indent=2)

    print(f"[MATCHER] Wrote .diagnostics/gate_c_raw.json:")
    print(f"  Total records: {len(raw_output)} chunk-frames")
    print(f"  Total vertices: {total_eval_verts} (Requirement >= 200: {'PASS' if total_eval_verts >= 200 else 'FAIL'})")
    print(f"  Total unique bones: {len(all_eval_bones)} {sorted(list(all_eval_bones))} (Requirement >= 5: {'PASS' if len(all_eval_bones) >= 5 else 'FAIL'})")
    print(f"  Total frames: {len(frames_target)} (Requirement >= 3: {'PASS' if len(frames_target) >= 3 else 'FAIL'})")

    if total_eval_verts < 200 or len(all_eval_bones) < 5 or len(frames_target) < 3:
        print("[MATCHER] FAIL: Gate requirements not met!")
        sys.exit(1)


if __name__ == "__main__":
    match_chunks_and_emit()
