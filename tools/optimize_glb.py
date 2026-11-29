#!/usr/bin/env python3
"""
tools/optimize_glb.py
=====================
Herramienta de optimización y reducción de polígonos para modelos GLB destinados a THAW.
Los modelos de personajes en el motor de THAW (2005) tienen presupuestos estrictos de memoria:
  - Vértices recomendados: 2,500 - 3,500 vértices (vainilla Mindy tiene ~2,777 vértices).
  - Triángulos: ~1,500 - 4,500.
  - Textura base: máx 1024x1024 (el motor reescala a 256x256 / 128x128 según target).
  - Tiras de índices: < 10,000 índices (evita desbordar el heap de peatones del motor).

Modelos con >10,000 vértices o >50,000 índices (como modelos crudos de Mixamo de 47MB con 17,383 vértices)
exceden el pool de memoria del motor Xbox 360, provocando violaciones de acceso (crash / freeze con FPS infinito)
al intentar instanciar al peatón en la escena.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path


BLENDER_SCRIPT = """
import bpy
import bmesh
import sys
import os

input_path = os.environ['OPT_INPUT_GLB']
output_path = os.environ['OPT_OUTPUT_GLB']
target_verts = int(os.environ.get('OPT_TARGET_VERTS', '2800'))

# Reset
bpy.ops.wm.read_factory_settings(use_empty=True)

# Import GLB
bpy.ops.import_scene.gltf(filepath=input_path)

mesh_objs = [obj for obj in bpy.data.objects if obj.type == 'MESH']
skinned_objs = [obj for obj in mesh_objs if len(obj.vertex_groups) > 0]

char = skinned_objs[0] if skinned_objs else (mesh_objs[0] if mesh_objs else None)
if not char:
    print('ERROR: No mesh found in GLB', file=sys.stderr)
    sys.exit(1)

orig_verts = len(char.data.vertices)
orig_polys = len(char.data.polygons)
print(f'[optimize] Mesh original: {char.name} ({orig_verts} vertices, {orig_polys} poligonos)')

if orig_verts > target_verts:
    ratio = max(0.05, min(1.0, target_verts / max(1, orig_verts)))
    print(f'[optimize] Aplicando decimate con ratio={ratio:.3f} (target ~{target_verts} vertices)')
    
    dec = char.modifiers.new(name='Decimate', type='DECIMATE')
    dec.ratio = ratio
    bpy.context.view_layer.objects.active = char
    bpy.ops.object.modifier_apply(modifier='Decimate')
    
    # Limpiar vertices sueltos generados por decimate
    bm = bmesh.new()
    bm.from_mesh(char.data)
    loose = [v for v in bm.verts if not v.link_faces]
    if loose:
        bmesh.ops.delete(bm, geom=loose, context='VERTS')
    bm.to_mesh(char.data)
    bm.free()

print(f'[optimize] Mesh final: {len(char.data.vertices)} vertices, {len(char.data.polygons)} poligonos')

# Eliminar animaciones/clips no necesarios para el bind pose de THAW
for a in list(bpy.data.actions):
    bpy.data.actions.remove(a)

# Optimizar texturas incrustadas: reescalar a max 1024x1024
for img in bpy.data.images:
    w, h = img.size
    if w > 1024 or h > 1024:
        new_w = min(1024, w)
        new_h = min(1024, h)
        print(f'[optimize] Reescalando textura {img.name} de {w}x{h} a {new_w}x{new_h}')
        img.scale(new_w, new_h)

# Exportar GLB limpio
os.makedirs(os.path.dirname(os.path.abspath(output_path)), exist_ok=True)
bpy.ops.export_scene.gltf(
    filepath=output_path,
    export_format='GLB',
    export_animations=False,
    export_skins=True,
    export_apply=False
)
print(f'[optimize] Exportado con exito a: {output_path}')
"""


def optimize_glb(input_path: str, output_path: str, target_verts: int = 2800) -> bool:
    inp = Path(input_path).resolve()
    out = Path(output_path).resolve()
    if not inp.exists():
        print(f"ERROR: Archivo no encontrado: {inp}", file=sys.stderr)
        return False

    with tempfile.NamedTemporaryFile("w", suffix=".py", delete=False) as f:
        f.write(BLENDER_SCRIPT)
        script_file = f.name

    env = os.environ.copy()
    env["OPT_INPUT_GLB"] = str(inp)
    env["OPT_OUTPUT_GLB"] = str(out)
    env["OPT_TARGET_VERTS"] = str(target_verts)

    cmd = ["blender", "-b", "--python", script_file]
    try:
        res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        print(res.stdout)
        return res.returncode == 0 and out.exists()
    finally:
        if os.path.exists(script_file):
            os.remove(script_file)


def main():
    parser = argparse.ArgumentParser(description="Optimiza un archivo GLB para el presupuesto de peatones de THAW.")
    parser.add_argument("input", help="Ruta al archivo .glb de entrada")
    parser.add_argument("output", nargs="?", help="Ruta al archivo .glb optimizado de salida (por defecto: <nombre>_optimized.glb)")
    parser.add_argument("--target-verts", type=int, default=2800, help="Numero objetivo de vertices (default: 2800)")

    args = parser.parse_args()
    inp = Path(args.input)
    out = Path(args.output) if args.output else inp.parent / f"{inp.stem}_optimized.glb"

    print(f"Optimizando modelo: {inp} -> {out} (target {args.target_verts} vertices)...")
    ok = optimize_glb(str(inp), str(out), args.target_verts)
    if ok:
        print(f"\n[EXITO] Modelo optimizado guardado en: {out}")
        print(f"Tamano original: {inp.stat().st_size / (1024*1024):.2f} MB")
        print(f"Tamano optimizado: {out.stat().st_size / (1024*1024):.2f} MB")
        sys.exit(0)
    else:
        print("\n[ERROR] Fallo la optimizacion con Blender", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
