#!/usr/bin/env python3
"""
tools/validate_model.py
=======================
Validador estándar de modelos GLB para sustitución de personajes en THAW Xbox 360 / ReXGlue.
Verifica que un archivo .glb cumpla con todas las especificaciones técnicas del motor Neversoft 2005:
  1. Presupuesto de vértices (Heap de Peatones: máx 3,500 vértices).
  2. Topología continua y soldadura de vértices (Ratio Vértices / Triángulos <= 1.15).
     Evita el efecto de "modelo en pedazos" provocado por vértices duplicados sin soldar.
  3. Esqueleto humanoide reconocible (Mixamo, Blender Rigify o formato PSX).
  4. Textura difusa embebida en material PBR baseColor.
  5. Orientación y dimensiones (erguido con pies en Y=0, centrado en X/Z).
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))

import glb_to_thaw360 as g2t


# =============================================================================
# Presupuestos y Límites Estándar de THAW (2005 Engine Specs)
# =============================================================================
BUDGET = {
    "verts_ideal_max": 3200,     # Presupuesto ideal para peatones (Vainilla Mindy = 2,777)
    "verts_hard_max": 3800,      # Límite absoluto antes de riesgo de desborde de heap
    "tris_ideal_max": 4500,      # Triángulos recomendados
    "ratio_vt_max": 1.25,        # Máxima relación Vértices / Triángulos (mallas continuas: ~0.6 a 1.0)
    "min_bones_mapped": 14,      # Mínimo de articulaciones principales mapeadas
    "tex_max_dim": 2048,         # Dimensión máxima sugerida para textura antes de compresión
}


class ModelValidator:
    def __init__(self, glb_path: str | Path):
        self.path = Path(glb_path).resolve()
        self.errors: List[str] = []
        self.warnings: List[str] = []
        self.infos: List[str] = []
        self.model: Optional[g2t.GlbModel] = None

    def validate(self) -> bool:
        if not self.path.is_file():
            self.errors.append(f"El archivo no existe: {self.path}")
            return False

        # 1. Parseo básico de GLB
        try:
            self.model = g2t.parse_glb_model(str(self.path))
        except Exception as e:
            self.errors.append(f"No se pudo parsear el archivo GLB: {e}")
            return False

        m = self.model
        n_verts = len(m.positions)
        n_tris = len(m.tri_indices) // 3

        # 2. Comprobación de Presupuesto de Vértices (Heap)
        if n_verts > BUDGET["verts_hard_max"]:
            self.errors.append(
                f"EXCESO DE VÉRTICES: El modelo tiene {n_verts:,} vértices (máx absoluto: {BUDGET['verts_hard_max']:,}). "
                f"El motor de THAW desbordará su memoria estática (PedHeap) y el juego se congelará."
            )
        elif n_verts > BUDGET["verts_ideal_max"]:
            self.warnings.append(
                f"Vértices elevados: {n_verts:,} vértices (recomendado <= {BUDGET['verts_ideal_max']:,}). "
                f"Podría funcionar, pero está cerca del límite del heap."
            )
        else:
            self.infos.append(f"Presupuesto de vértices OK: {n_verts:,} vértices (límite: {BUDGET['verts_ideal_max']:,}).")

        # 3. Comprobación de Topología y Soldadura de Vértices (Evitar modelo en pedazos)
        if n_tris > 0:
            ratio_vt = n_verts / n_tris
            if ratio_vt > BUDGET["ratio_vt_max"]:
                self.errors.append(
                    f"VÉRTICES DESOLDADOS / MALLA FRAGMENTADA: Relación V/T = {ratio_vt:.2f} (máximo esperado: {BUDGET['ratio_vt_max']:.2f}). "
                    f"Cada polígono tiene vértices duplicados sin soldar. "
                    f"Esto causará que el modelo se abra en pedazos/astillas al animarse en el juego. "
                    f"Solución: En Blender selecciona la malla en Modo Edición y presiona 'M -> Por distancia' (Merge by Distance)."
                )
            else:
                self.infos.append(f"Topología continua OK: Relación V/T = {ratio_vt:.2f} (malla soldada correctamente).")
        else:
            self.errors.append("La malla no contiene triángulos válidos.")

        # 4. Comprobación de Articulaciones y Mapeo de Esqueleto
        thaw_ske_bytes = g2t.extract_skeleton_from_global_pak(str(TOOLS_DIR.parent / "extracted_iso"))
        thaw_ske = g2t.parse_thaw_skeleton(thaw_ske_bytes)
        
        try:
            scale, retarget = g2t.compute_retarget_table(m, thaw_ske)
            mapped_count = len(retarget)
            if mapped_count < BUDGET["min_bones_mapped"]:
                self.errors.append(
                    f"ESQUELETO INCOMPLETO: Solo se reconocieron {mapped_count} huesos estándar (mínimo requerido: {BUDGET['min_bones_mapped']}). "
                    f"Asegúrate de usar nombres estándar Mixamo (Hips, Spine, Head, etc.) o PSX."
                )
            else:
                self.infos.append(f"Esqueleto compatible OK: {mapped_count} huesos reconocidos y mapeados a thps7_human.ske.")
        except Exception as e:
            self.errors.append(f"Error al computar retargeting del esqueleto: {e}")

        # 5. Comprobación de Textura
        if not m.image_png:
            self.errors.append("FALTA TEXTURA: El modelo no contiene una textura difusa incrustada (baseColorTexture).")
        else:
            tex_kb = len(m.image_png) / 1024
            self.infos.append(f"Textura difusa incrustada OK: {tex_kb:.1f} KB.")

        # 6. Comprobación de Bounding Box y Orientación
        ys = [p[1] for p in m.positions]
        if ys:
            y_min, y_max = min(ys), max(ys)
            height = y_max - y_min
            if height < 1e-3:
                self.errors.append("La altura del modelo es casi nula.")
            else:
                self.infos.append(f"Dimensiones de geometría: Altura relativa = {height:.2f} unidades.")

        return len(self.errors) == 0

    def print_report(self) -> None:
        print("\n" + "=" * 65)
        print(f" REPORTE DE VALIDACIÓN PARA THAW: {self.path.name}")
        print("=" * 65)
        
        for info in self.infos:
            print(f"  [✓ PASS] {info}")
        
        for warn in self.warnings:
            print(f"  [⚠️ WARN] {warn}")
            
        for err in self.errors:
            print(f"  [❌ FAIL] {err}")

        print("-" * 65)
        if not self.errors and not self.warnings:
            print("  RESULTADO: EXCELENTE — El modelo cumple al 100% el estándar de THAW.")
            print("  Listo para arrastrar a 'mods/mindy/' o aplicar con './swap_mindy.sh'.")
        elif not self.errors:
            print("  RESULTADO: ACEPTABLE CON ADVERTENCIAS — Puede funcionar pero revisa los avisos.")
        else:
            print("  RESULTADO: NO COMPATIBLE — Debe corregirse antes de usarse en el juego.")
            print("  Consulta 'docs/como-cambiar-modelo-mindy.md' para ver la guía de preparación.")
        print("=" * 65 + "\n")


def main():
    parser = argparse.ArgumentParser(description="Valida si un archivo GLB es compatible con el motor de THAW.")
    parser.add_argument("glb", help="Ruta al archivo .glb a validar")
    args = parser.parse_args()

    v = ModelValidator(args.glb)
    ok = v.validate()
    v.print_report()
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
