#!/usr/bin/env python3
"""
tools/mod_studio/server.py
Local HTTP + REST API server for THAW Mod Studio.
Zero external web framework dependencies (uses Python stdlib ThreadingHTTPServer).
"""
from __future__ import annotations

import argparse
import io
import json
import math
import mimetypes
import os
import shutil
import subprocess
import sys
import tempfile
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlparse

from PIL import Image

STUDIO_DIR = Path(__file__).resolve().parent
STATIC_DIR = STUDIO_DIR / "static"
REPO_ROOT = STUDIO_DIR.parents[1]
DATA_ROOT = Path(os.environ["THAW_DATA_DIR"]).resolve() if os.environ.get("THAW_DATA_DIR") else REPO_ROOT
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
if str(STUDIO_DIR) not in sys.path:
    sys.path.insert(0, str(STUDIO_DIR))

import hptex
import vanilla_extractor as ve
import board_manager as bm
import music_manager as mm
import hud_manager as hm
import world_manager as wm
import skater_manager as sm

MODS_TEX_DIR = ve.MODS_TEX_DIR
MODS_TEX_SRC_DIR = ve.MODS_TEX_SRC_DIR
UPLOAD_WORK_DIR = DATA_ROOT / ".cache" / "mod_studio" / "uploads"


def _blender_clean_glb(src_glb: Path, dst_glb: Path, rot_z_deg: float, auto_clean: bool) -> str:
    """Safely strip animations and stray unparented meshes via Blender CLI without breaking armature bind matrices."""
    script = f"""
import bpy, math
from mathutils import Matrix

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath={str(src_glb)!r})

if {bool(auto_clean)!r}:
    for act in list(bpy.data.actions):
        bpy.data.actions.remove(act)
    for o in bpy.data.objects:
        if o.animation_data:
            o.animation_data_clear()
        if o.type == 'ARMATURE':
            for pb in o.pose.bones:
                pb.matrix_basis.identity()
    bpy.context.view_layer.update()

arms = [o for o in bpy.data.objects if o.type == 'ARMATURE']
meshes = [o for o in bpy.data.objects if o.type == 'MESH']
if arms and {bool(auto_clean)!r}:
    arm = arms[0]
    # Remove stray meshes that are not skinned to the primary armature
    for m in list(meshes):
        has_arm_mod = any(mod.type == 'ARMATURE' and mod.object == arm for mod in m.modifiers)
        if m.parent != arm and not has_arm_mod:
            bpy.data.objects.remove(m, do_unlink=True)
    bpy.context.view_layer.update()
elif not arms and meshes:
    rot_rad = math.radians({float(rot_z_deg)!r})
    if abs(rot_rad) > 1e-4:
        for m in meshes:
            m.matrix_world = Matrix.Rotation(rot_rad, 4, 'Z') @ m.matrix_world
        bpy.context.view_layer.update()
    bpy.ops.object.select_all(action='DESELECT')
    for m in meshes:
        m.select_set(True)
    bpy.context.view_layer.objects.active = meshes[0]
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    bpy.context.view_layer.update()

bpy.ops.export_scene.gltf(
    filepath={str(dst_glb)!r},
    export_format='GLB',
    export_animations=False,
    export_skins=True,
    export_materials='EXPORT',
    export_image_format='AUTO',
)
print('BLENDER_CLEAN_OK')
"""
    proc = subprocess.run(
        ["blender", "--background", "--python-expr", script],
        capture_output=True,
        text=True,
        timeout=120,
    )
    if proc.returncode != 0 or not dst_glb.is_file():
        raise RuntimeError(f"Blender cleanup failed:\n{proc.stderr[-1000:]}\n{proc.stdout[-500:]}")
    return proc.stdout[-500:]


class ModStudioHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args) -> None:
        # Quiet static asset logs; log API requests
        if args and str(args[0]).startswith(("GET /api/", "POST /api/", "DELETE /api/")):
            sys.stderr.write(f"[mod-studio] {fmt % args}\n")

    def _send_json(self, data: object, status: int = 200) -> None:
        raw = json.dumps(data).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(raw)

    def _send_bytes(self, data: bytes, content_type: str, cache: str = "no-store") -> None:
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", cache)
        self.end_headers()
        self.wfile.write(data)

    def _send_file(self, path: Path, content_type: str | None = None, download_name: str | None = None) -> None:
        if not path.is_file():
            self._send_json({"error": "Not found"}, status=404)
            return
        data = path.read_bytes()
        ctype = content_type or mimetypes.guess_type(str(path))[0] or "application/octet-stream"
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-cache")
        if download_name:
            self.send_header("Content-Disposition", f'attachment; filename="{download_name}"')
        self.end_headers()
        self.wfile.write(data)

    def _send_audio_file(self, path: Path) -> None:
        if not path.is_file():
            self._send_json({"error": "Not found"}, status=404)
            return
        file_size = path.stat().st_size
        ctype = mm.get_mime_type(path)
        range_hdr = self.headers.get("Range")
        start = 0
        end = file_size - 1
        is_partial = False

        if range_hdr and range_hdr.startswith("bytes="):
            spec = range_hdr[len("bytes="):].split(",")[0].strip()
            start_s, _, end_s = spec.partition("-")
            try:
                start = int(start_s) if start_s else 0
                end = int(end_s) if end_s else file_size - 1
            except ValueError:
                start, end = 0, file_size - 1
            start = max(0, min(start, file_size - 1))
            end = max(start, min(end, file_size - 1))
            is_partial = True

        length = end - start + 1
        self.send_response(206 if is_partial else 200)
        self.send_header("Content-Type", ctype)
        self.send_header("Accept-Ranges", "bytes")
        if is_partial:
            self.send_header("Content-Range", f"bytes {start}-{end}/{file_size}")
        self.send_header("Content-Length", str(length))
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()

        try:
            with path.open("rb") as fh:
                fh.seek(start)
                remaining = length
                while remaining > 0:
                    chunk = fh.read(min(65536, remaining))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    remaining -= len(chunk)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            # Normal when browser switches tracks or seeks mid-stream
            pass

    def _read_body(self) -> bytes:
        length = int(self.headers.get("Content-Length", "0"))
        if length <= 0:
            return b""
        return self.rfile.read(length)

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        path = unquote(parsed.path)
        qs = parse_qs(parsed.query)

        try:
            if path == "/api/catalog":
                items = ve.build_catalog()
                self._send_json({"items": items})
                return

            if path == "/api/music":
                self._send_json(mm.list_tracks())
                return

            if path == "/api/skaters":
                skaters = sm.discover_skaters()
                self._send_json({
                    "skaters": skaters,
                    "count": len(skaters),
                    "folder": "mods/skaters/",
                })
                return

            if path.startswith("/api/skaters/portrait/") and path.endswith(".png"):
                sid = path[len("/api/skaters/portrait/") : -len(".png")].strip("/")
                try:
                    png_bytes = sm.get_portrait_png_bytes(sid)
                except KeyError:
                    self._send_json({"error": "Skater not found"}, status=404)
                    return
                self._send_bytes(png_bytes, "image/png", cache="no-store")
                return

            if path.startswith("/api/music/file/"):
                fname = path[len("/api/music/file/"):]
                fpath = mm.get_track_file_path(fname)
                if not fpath:
                    self._send_json({"error": f"Track not found: {fname}"}, status=404)
                    return
                self._send_audio_file(fpath)
                return

            if path == "/api/world/zones":
                self._send_json({"zones": wm.list_zones()})
                return

            if path.startswith("/api/world/zone/"):
                zid = path[len("/api/world/zone/"):].strip("/")
                self._send_json(wm.list_zone_textures(zid))
                return

            if path.startswith("/api/world/vanilla/") and path.endswith(".png"):
                rest = path[len("/api/world/vanilla/") : -len(".png")]
                parts = rest.split("/", 1)
                if len(parts) != 2:
                    self._send_json({"error": "Invalid world texture path"}, status=400)
                    return
                zid, csum = parts[0], parts[1].lower()
                png = wm.get_vanilla_world_png_path(zid, csum)
                if not png:
                    self._send_json({"error": f"World texture {csum} not found in {zid}"}, status=404)
                    return
                dl = f"{csum}.png" if qs.get("download") == ["1"] else None
                self._send_file(png, "image/png", download_name=dl)
                return

            if path.startswith("/api/world/pack/") and path.endswith(".zip"):
                zid = path[len("/api/world/pack/") : -len(".zip")].strip("/")
                zbytes, dl_name = wm.export_zone_pack_zip(zid)
                self.send_response(200)
                self.send_header("Content-Type", "application/zip")
                self.send_header("Content-Length", str(len(zbytes)))
                self.send_header("Content-Disposition", f'attachment; filename="{dl_name}"')
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                self.wfile.write(zbytes)
                return

            if path.startswith("/api/hud/pack/") and path.endswith(".zip"):
                cat = path[len("/api/hud/pack/") : -len(".zip")].strip("/").lower()
                zbytes, dl_name = hm.export_hud_pack_zip(cat)
                self.send_response(200)
                self.send_header("Content-Type", "application/zip")
                self.send_header("Content-Length", str(len(zbytes)))
                self.send_header("Content-Disposition", f'attachment; filename="{dl_name}"')
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                self.wfile.write(zbytes)
                return

            if path == "/api/hud":
                self._send_json({"items": hm.list_hud_sprites()})
                return

            if path.startswith("/api/hud/vanilla/") and path.endswith(".png"):
                sid = path[len("/api/hud/vanilla/") : -len(".png")].lower()
                png = hm.get_vanilla_hud_png_path(sid)
                if not png:
                    self._send_json({"error": f"HUD sprite {sid} not found"}, status=404)
                    return
                dl = f"thaw_hud_{sid}.png" if qs.get("download") == ["1"] else None
                self._send_file(png, "image/png", download_name=dl)
                return

            if path.startswith("/api/hud/override/") and path.endswith(".png"):
                sid = path[len("/api/hud/override/") : -len(".png")].lower()
                png = hm.MODS_HUD_SRC_DIR / f"{sid}.png"
                self._send_file(png, "image/png")
                return

            if path == "/api/boards":
                items = bm.list_boards()
                self._send_json({
                    "items": items,
                    "deck_bottom_tex": bm.DECK_BOTTOM_TEX_CSUM,
                    "deck_top_tex": bm.DECK_TOP_TEX_CSUM,
                })
                return

            if path == "/api/boards/mesh":
                data = ve.extract_vanilla_npc_preview("skater_male__board_default_xen")
                self._send_json(data)
                return

            if path.startswith("/api/boards/vanilla/") and path.endswith(".png"):
                bid = path[len("/api/boards/vanilla/") : -len(".png")].lower()
                png = bm.get_vanilla_board_png_path(bid)
                if not png:
                    self._send_json({"error": f"Board {bid} not found"}, status=404)
                    return
                dl = f"thaw_board_{bid}.png" if qs.get("download") == ["1"] else None
                self._send_file(png, "image/png", download_name=dl)
                return

            if path.startswith("/api/boards/override/") and path.endswith(".png"):
                bid = path[len("/api/boards/override/") : -len(".png")].lower()
                png = bm.MODS_BOARDS_SRC_DIR / f"{bid}.png"
                self._send_file(png, "image/png")
                return

            if path.startswith("/api/npc/") and path.endswith("/custom.glb"):
                npc_id = path[len("/api/npc/") : -len("/custom.glb")]
                preview_glb = ve.MODS_NPCS_DIR / npc_id / "preview.glb"
                if not preview_glb.is_file():
                    preview_glb = UPLOAD_WORK_DIR / f"{npc_id}_upload.glb"
                self._send_file(preview_glb, "model/gltf-binary")
                return

            if path.startswith("/api/npc/") and path.endswith("/vanilla.glb"):
                npc_id = path[len("/api/npc/") : -len("/vanilla.glb")]
                glb_bytes, dl_name = ve.export_vanilla_npc_glb(npc_id)
                self.send_response(200)
                self.send_header("Content-Type", "model/gltf-binary")
                self.send_header("Content-Length", str(len(glb_bytes)))
                self.send_header("Content-Disposition", f'attachment; filename="{dl_name}"')
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                self.wfile.write(glb_bytes)
                return

            if path.startswith("/api/npc/") and path.endswith("/vanilla"):
                npc_id = path[len("/api/npc/") : -len("/vanilla")]
                data = ve.extract_vanilla_npc_preview(npc_id)
                self._send_json(data)
                return

            if path.startswith("/api/texture/vanilla/") and path.endswith(".png"):
                csum = path[len("/api/texture/vanilla/") : -len(".png")]
                png = ve.get_vanilla_texture_png_path(csum)
                if not png:
                    self._send_json({"error": f"Texture {csum} not cached"}, status=404)
                    return
                dl = f"thaw_vanilla_{csum}.png" if qs.get("download") == ["1"] else None
                self._send_file(png, "image/png", download_name=dl)
                return

            if path.startswith("/api/texture/override/") and path.endswith(".png"):
                csum = path[len("/api/texture/override/") : -len(".png")].lower()
                if not csum.startswith("0x"):
                    csum = "0x" + csum
                png = MODS_TEX_SRC_DIR / f"{csum}.png"
                self._send_file(png, "image/png")
                return

            # Static files
            rel = "index.html" if path in ("/", "") else path.lstrip("/")
            static_file = (STATIC_DIR / rel).resolve()
            if STATIC_DIR.resolve() not in static_file.parents and static_file != STATIC_DIR.resolve():
                self._send_json({"error": "Forbidden"}, status=403)
                return
            self._send_file(static_file)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        except FileNotFoundError as ex:
            self._send_json({"error": str(ex)}, status=404)
        except Exception as ex:
            traceback.print_exc()
            self._send_json({"error": str(ex)}, status=500)

    def do_POST(self) -> None:
        parsed = urlparse(self.path)
        path = unquote(parsed.path)
        qs = parse_qs(parsed.query)

        try:
            if path.startswith("/api/texture/override/"):
                csum = path[len("/api/texture/override/") :].lower().strip("/")
                if not csum.startswith("0x"):
                    csum = "0x" + csum
                # Validate hex
                val = int(csum[2:], 16)
                csum = f"0x{val:08x}"

                body = self._read_body()
                if not body:
                    self._send_json({"error": "Empty image upload"}, status=400)
                    return
                img = Image.open(io.BytesIO(body)).convert("RGBA")
                MODS_TEX_DIR.mkdir(parents=True, exist_ok=True)
                MODS_TEX_SRC_DIR.mkdir(parents=True, exist_ok=True)

                src_png = MODS_TEX_SRC_DIR / f"{csum}.png"
                img.save(src_png, format="PNG")

                out_hptex = MODS_TEX_DIR / f"{csum}.hptex"
                res = hptex.encode_image_to_hptex(img, out_hptex, size=None, flip_v=False, fmt="auto")
                self._send_json({
                    "ok": True,
                    "checksum": csum,
                    "width": res["width"],
                    "height": res["height"],
                    "format": res["format"],
                    "mips": res["mips"],
                    "hptex_path": str(out_hptex.relative_to(REPO_ROOT)),
                    "override_url": f"/api/texture/override/{csum}.png",
                })
                return

            if path.startswith("/api/npc/") and path.endswith("/restore-textures"):
                npc_id = path[len("/api/npc/") : -len("/restore-textures")]
                preview = ve.extract_vanilla_npc_preview(npc_id)
                removed = []
                for t in preview["textures"]:
                    csum = t["checksum"].lower()
                    for f in (MODS_TEX_DIR / f"{csum}.hptex", MODS_TEX_SRC_DIR / f"{csum}.png"):
                        if f.is_file():
                            f.unlink()
                            removed.append(csum)
                self._send_json({"ok": True, "removed": sorted(set(removed))})
                return

            if path.startswith("/api/npc/") and path.endswith("/install-wpc"):
                npc_id = path[len("/api/npc/") : -len("/install-wpc")]
                item = ve.find_catalog_item(npc_id)
                if not item:
                    self._send_json({"error": f"Unknown NPC: {npc_id}"}, status=404)
                    return

                payload = json.loads(self._read_body().decode("utf-8") or "{}")
                skater_folder = str(payload.get("skater_dir") or "").strip()
                if not skater_folder:
                    self._send_json({"error": "Missing skater_dir"}, status=400)
                    return

                # Resolve against mods/skaters/
                skaters = sm.discover_skaters()
                matched = None
                for sk in skaters:
                    if (
                        sk.get("id") == skater_folder
                        or sk.get("rel_dir") == skater_folder
                        or sk.get("folder") == skater_folder
                    ):
                        matched = sk
                        break
                if not matched:
                    self._send_json({"error": f"Skater not found in mods/skaters/: {skater_folder}"}, status=404)
                    return

                from npc_convert import NPC_PRESETS

                target_skins: list[str] = []
                hide_skins: list[str] = []
                keep_skins: list[str] = []
                hide_global = False
                hide_other_parts = False

                preset_key = item.get("preset")
                if preset_key and preset_key in NPC_PRESETS:
                    p = NPC_PRESETS[preset_key]
                    target_skins = list(p.get("target_skins", []))
                    hide_skins = list(p.get("hide_skins", []))
                    keep_skins = list(p.get("keep_skins", []))
                    hide_global = bool(p.get("hide_global", False))
                    hide_other_parts = bool(p.get("hide_other_parts", False))
                else:
                    preview = ve.extract_vanilla_npc_preview(npc_id)
                    target_skins = [preview["skin_checksum"]]

                rel_dir = matched.get("rel_dir") or matched.get("folder")
                wpc_rel = f"mods/skaters/{rel_dir}"
                mf = ve.get_active_manifest()
                npcs_list = [e for e in mf.get("npcs", []) if e.get("id") != npc_id]
                new_entry = {
                    "id": npc_id,
                    "target_skins": target_skins,
                    "hide_skins": hide_skins,
                    "keep_skins": keep_skins,
                    "hide_global": hide_global,
                    "hide_other_parts": hide_other_parts,
                    "wpc_dir": wpc_rel,
                    "wpc_id": matched.get("id", ""),
                    "wpc_name": matched.get("display_name") or rel_dir,
                }
                npcs_list.append(new_entry)
                mf["npcs"] = npcs_list
                ve.save_manifest(mf)
                self._send_json({"ok": True, "entry": new_entry})
                return

            if path.startswith("/api/npc/") and path.endswith("/install-model"):
                npc_id = path[len("/api/npc/") : -len("/install-model")]
                item = ve.find_catalog_item(npc_id)
                if not item:
                    self._send_json({"error": f"Unknown NPC: {npc_id}"}, status=404)
                    return

                body = self._read_body()
                if not body:
                    self._send_json({"error": "Empty upload"}, status=400)
                    return

                # Auto-detect reTHAWed skater .zip package (PK\x03\x04) containing .skin.wpc + .tex.wpc
                if body[:4] == b"PK\x03\x04":
                    UPLOAD_WORK_DIR.mkdir(parents=True, exist_ok=True)
                    zip_path = UPLOAD_WORK_DIR / f"{npc_id}_rethawed.zip"
                    zip_path.write_bytes(body)
                    cmd = [
                        sys.executable,
                        str(TOOLS_DIR / "rethawed_import.py"),
                        "--src", str(zip_path),
                        "--id", npc_id,
                    ]
                    if item.get("preset"):
                        cmd.extend(["--preset", item["preset"]])
                    proc = subprocess.run(cmd, cwd=str(REPO_ROOT), capture_output=True, text=True, timeout=180)
                    if proc.returncode != 0:
                        self._send_json({
                            "error": f"rethawed_import.py failed:\n{proc.stderr}\n{proc.stdout}"
                        }, status=500)
                        return
                    try:
                        result_obj = json.loads(proc.stdout.strip().splitlines()[-1] if proc.stdout.strip().startswith("{") is False else proc.stdout)
                    except Exception:
                        result_obj = {"raw": proc.stdout}
                    self._send_json({"ok": True, "result": result_obj})
                    return

                height_in = float(qs.get("height", [str(item["default_height_in"])])[0])
                tex_size = int(qs.get("tex_size", ["1024"])[0])
                rot_z_deg = float(qs.get("rot_z_deg", ["0"])[0])
                rig = qs.get("rig", ["mixamo"])[0]
                auto_clean = qs.get("auto_clean", ["1"])[0] in ("1", "true", "yes")

                UPLOAD_WORK_DIR.mkdir(parents=True, exist_ok=True)
                raw_glb = UPLOAD_WORK_DIR / f"{npc_id}_upload.glb"
                raw_glb.write_bytes(body)

                glb_for_convert = raw_glb
                blender_log = ""
                if auto_clean:
                    clean_glb = UPLOAD_WORK_DIR / f"{npc_id}_clean.glb"
                    blender_log = _blender_clean_glb(raw_glb, clean_glb, 0.0, auto_clean)
                    # Sanity check: ensure Blender glTF re-export didn't distort mesh bounds
                    try:
                        def _glb_max_extent(p: Path) -> float:
                            raw_b = p.read_bytes()
                            jl = int.from_bytes(raw_b[12:16], "little")
                            gj = json.loads(raw_b[20 : 20 + jl].decode("utf-8"))
                            spans = []
                            for m in gj.get("meshes", []):
                                for pr in m.get("primitives", []):
                                    pa = gj["accessors"][pr["attributes"]["POSITION"]]
                                    if "min" in pa and "max" in pa:
                                        spans.extend(abs(b - a) for a, b in zip(pa["min"], pa["max"]))
                            return max(spans) if spans else 1.0
                        ext_before = _glb_max_extent(raw_glb)
                        ext_after = _glb_max_extent(clean_glb)
                        if ext_after <= ext_before * 3.0 and ext_after >= ext_before * 0.25:
                            glb_for_convert = clean_glb
                        else:
                            blender_log += f"\n[safe-fallback] Blender distorted bounds ({ext_before:.2f} -> {ext_after:.2f}); using original GLB."
                    except Exception:
                        glb_for_convert = clean_glb

                cmd = [
                    sys.executable,
                    str(TOOLS_DIR / "npc_convert.py"),
                    "--glb", str(glb_for_convert),
                    "--id", npc_id,
                    "--rig", rig,
                    "--height", f"{height_in:.2f}",
                    "--tex-size", str(tex_size),
                    "--yaw", f"{rot_z_deg:.2f}",
                    "--native-64bit",
                    "--vanilla-npc-id", npc_id,
                ]
                if item.get("preset"):
                    cmd.extend(["--preset", item["preset"]])
                else:
                    # Compute skin checksum for non-preset NPCs
                    preview = ve.extract_vanilla_npc_preview(npc_id)
                    cmd.extend(["--target-skin", preview["skin_checksum"]])

                proc = subprocess.run(cmd, cwd=str(REPO_ROOT), capture_output=True, text=True, timeout=180)
                if proc.returncode != 0:
                    self._send_json({
                        "error": f"npc_convert.py failed:\n{proc.stderr}\n{proc.stdout}"
                    }, status=500)
                    return

                # Save preview GLB + metadata so Mod Studio displays the installed custom model in 3D
                try:
                    npc_out_dir = ve.MODS_NPCS_DIR / npc_id
                    npc_out_dir.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(glb_for_convert, npc_out_dir / "preview.glb")
                    (npc_out_dir / "preview_meta.json").write_text(
                        json.dumps({"height_in": height_in, "rot_z_deg": rot_z_deg}),
                        encoding="utf-8",
                    )
                except Exception:
                    pass

                try:
                    conv_result = json.loads(proc.stdout)
                except Exception:
                    conv_result = {"raw_output": proc.stdout}

                self._send_json({
                    "ok": True,
                    "result": conv_result,
                    "blender_cleaned": bool(blender_log),
                })
                return

            if path.startswith("/api/world/pack/"):
                zid = path[len("/api/world/pack/"):].strip("/")
                body = self._read_body()
                if not body:
                    self._send_json({"error": "Archivo .zip vacío"}, status=400)
                    return
                try:
                    res = wm.install_world_pack_zip(zid, body)
                    self._send_json(res)
                except ValueError as ve_err:
                    self._send_json({"error": str(ve_err)}, status=400)
                return

            if path.startswith("/api/world/zone/") and path.endswith("/restore"):
                zid = path[len("/api/world/zone/") : -len("/restore")].strip("/")
                removed = wm.restore_zone_textures(zid)
                self._send_json({"ok": True, "zone_id": zid, "removed": removed})
                return

            if path.startswith("/api/hud/pack/"):
                cat = path[len("/api/hud/pack/"):].strip("/").lower()
                body = self._read_body()
                if not body:
                    self._send_json({"error": "Archivo .zip vacío"}, status=400)
                    return
                try:
                    res = hm.install_hud_pack_zip(cat, body)
                    self._send_json(res)
                except ValueError as ve_err:
                    self._send_json({"error": str(ve_err)}, status=400)
                return

            if path.startswith("/api/hud/override/"):
                sid = path[len("/api/hud/override/") :].lower().strip("/")
                body = self._read_body()
                if not body:
                    self._send_json({"error": "Empty image upload"}, status=400)
                    return
                img = Image.open(io.BytesIO(body)).convert("RGBA")
                res = hm.install_hud_override(sid, img)
                self._send_json(res)
                return

            if path == "/api/hud/restore-all":
                restored = hm.restore_all_hud()
                self._send_json({"ok": True, "restored_hud": restored})
                return

            if path == "/api/music/upload":
                fname = qs.get("filename", [""])[0]
                body = self._read_body()
                if not fname or not body:
                    self._send_json({"error": "Falta filename o archivo vacío"}, status=400)
                    return
                res = mm.upload_track(fname, body)
                self._send_json(res)
                return

            if path == "/api/skaters/upload":
                fname = qs.get("filename", ["skater.zip"])[0]
                body = self._read_body()
                if not body:
                    self._send_json({"error": "Archivo .zip vacío"}, status=400)
                    return
                try:
                    res = sm.install_skater_zip(body, fname)
                    self._send_json(res)
                except ValueError as ve_err:
                    self._send_json({"error": str(ve_err)}, status=400)
                return

            if path == "/api/skaters/sync":
                res = sm.sync_roster()
                self._send_json(res)
                return

            if path == "/api/skaters/restore":
                res = sm.restore_vanilla()
                self._send_json(res)
                return

            if path.startswith("/api/boards/override/"):
                bid = path[len("/api/boards/override/") :].lower().strip("/")
                body = self._read_body()
                if not body:
                    self._send_json({"error": "Empty image upload"}, status=400)
                    return
                img = Image.open(io.BytesIO(body)).convert("RGBA")
                w = int(qs.get("w", ["512"])[0])
                h = int(qs.get("h", ["1024"])[0])
                fmt = qs.get("fmt", ["auto"])[0]
                res = bm.install_board_override(bid, img, width=w, height=h, fmt=fmt)
                self._send_json(res)
                return

            if path == "/api/boards/restore-all":
                restored = bm.restore_all_boards()
                self._send_json({"ok": True, "restored_boards": restored})
                return

            if path == "/api/restore-all":
                # 1. Clear manifest.json
                ve.save_manifest({"schema_version": 1, "npcs": []})
                # 2. Remove all .hptex and source PNGs in mods/textures/
                removed_tex = 0
                if MODS_TEX_DIR.is_dir():
                    for p in list(MODS_TEX_DIR.glob("*.hptex")):
                        p.unlink()
                        removed_tex += 1
                if MODS_TEX_SRC_DIR.is_dir():
                    for p in list(MODS_TEX_SRC_DIR.glob("*.png")):
                        p.unlink()
                # 3. Restore all modded skateboard graphics, HUD sprites & custom skaters
                restored_boards = bm.restore_all_boards()
                restored_hud = hm.restore_all_hud()
                try:
                    sm.restore_vanilla()
                except Exception:
                    pass
                self._send_json({"ok": True, "removed_textures": removed_tex, "restored_boards": restored_boards, "restored_hud": restored_hud})
                return

            self._send_json({"error": "Unknown endpoint"}, status=404)
        except Exception as ex:
            traceback.print_exc()
            self._send_json({"error": str(ex)}, status=500)

    def do_DELETE(self) -> None:
        parsed = urlparse(self.path)
        path = unquote(parsed.path)

        try:
            if path.startswith("/api/texture/override/"):
                csum = path[len("/api/texture/override/") :].lower().strip("/")
                if not csum.startswith("0x"):
                    csum = "0x" + csum
                for f in (MODS_TEX_DIR / f"{csum}.hptex", MODS_TEX_SRC_DIR / f"{csum}.png"):
                    if f.is_file():
                        f.unlink()
                self._send_json({"ok": True, "checksum": csum})
                return

            if path.startswith("/api/hud/override/"):
                sid = path[len("/api/hud/override/") :].lower().strip("/")
                res = hm.restore_hud_sprite(sid)
                self._send_json(res)
                return

            if path.startswith("/api/music/file/"):
                fname = path[len("/api/music/file/"):]
                res = mm.delete_track(fname)
                self._send_json(res)
                return

            if path.startswith("/api/skaters/"):
                sid = path[len("/api/skaters/"):].strip("/")
                try:
                    res = sm.delete_skater(sid)
                    self._send_json(res)
                except KeyError:
                    self._send_json({"error": "Skater not found"}, status=404)
                return

            if path.startswith("/api/boards/override/"):
                bid = path[len("/api/boards/override/") :].lower().strip("/")
                res = bm.restore_board(bid)
                self._send_json(res)
                return

            if path.startswith("/api/npc/") and path.endswith("/model"):
                npc_id = path[len("/api/npc/") : -len("/model")]
                mf = ve.get_active_manifest()
                mf["npcs"] = [e for e in mf.get("npcs", []) if e.get("id") != npc_id]
                ve.save_manifest(mf)
                self._send_json({"ok": True, "id": npc_id})
                return

            self._send_json({"error": "Unknown endpoint"}, status=404)
        except Exception as ex:
            traceback.print_exc()
            self._send_json({"error": str(ex)}, status=500)


class ReusableThreadingHTTPServer(ThreadingHTTPServer):
    allow_reuse_address = True


def main() -> None:
    ap = argparse.ArgumentParser(description="THAW Mod Studio local web server")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8765)
    args = ap.parse_args()

    server = ReusableThreadingHTTPServer((args.host, args.port), ModStudioHandler)
    print(f"THAW Mod Studio running at http://{args.host}:{args.port}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down THAW Mod Studio...")
        server.server_close()


if __name__ == "__main__":
    main()
