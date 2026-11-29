#!/usr/bin/env python3
"""
tools/sync_mindy.py — Sincronizador Plug & Play del modelo de Mindy en THAW.

Funcionamiento:
  - Si hay un archivo .glb en `mods/mindy/`:
      Lo compila y aplica atómicamente a los 22 archivos del juego (18 PAKs + TOC + 3 loose HD).
      Si ya está aplicado y no cambió, no hace nada (verificación en <0.02s).
  - Si se REMUEVE el archivo de `mods/mindy/`:
      Restaura automáticamente los 22 archivos a su estado original (100% vanilla)
      usando los backups .orig verificados por SHA-256.
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import subprocess
import sys
from pathlib import Path
from typing import Optional

TOOLS_DIR = Path(__file__).resolve().parent
ROOT_DIR = TOOLS_DIR.parent
MODS_MINDY_DIR = ROOT_DIR / "mods" / "mindy"
OUT_DIR = TOOLS_DIR / "out"
ACTIVE_FILE = OUT_DIR / "active_mindy.json"
TARGETS_FILE = TOOLS_DIR / "targets.json"
ISO_ROOT = ROOT_DIR / "extracted_iso"


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_custom_model() -> Optional[Path]:
    if not MODS_MINDY_DIR.is_dir():
        return None
    glbs = sorted(MODS_MINDY_DIR.glob("*.glb"))
    if not glbs:
        glbs = sorted(MODS_MINDY_DIR.glob("*.gltf"))
    if not glbs:
        return None
    for g in glbs:
        if g.name.lower() in ("mindy.glb", "model.glb"):
            return g
    return glbs[0]


def is_vanilla_active() -> bool:
    if not TARGETS_FILE.is_file():
        return True
    try:
        tcfg = json.loads(TARGETS_FILE.read_text(encoding="utf-8"))
        for pt in tcfg.get("paks", []):
            pak_p = ISO_ROOT / pt["iso_rel_path"]
            bak_p = pak_p.with_name(pak_p.name + ".orig")
            if bak_p.is_file():
                if pak_p.stat().st_size != bak_p.stat().st_size:
                    return False
        return True
    except Exception:
        return False


def get_current_status() -> dict:
    model = find_custom_model()
    vanilla = is_vanilla_active()
    active_state = {}
    if ACTIVE_FILE.is_file():
        try:
            active_state = json.loads(ACTIVE_FILE.read_text(encoding="utf-8"))
        except Exception:
            pass
    return {
        "model_in_folder": str(model.name) if model else None,
        "is_vanilla": vanilla,
        "active_state": active_state,
    }


def sync(quiet: bool = False) -> int:
    MODS_MINDY_DIR.mkdir(parents=True, exist_ok=True)
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    model = find_custom_model()

    if model is not None:
        h = sha256_file(model)
        if ACTIVE_FILE.is_file():
            try:
                active_state = json.loads(ACTIVE_FILE.read_text(encoding="utf-8"))
                if (
                    active_state.get("status") == "custom"
                    and active_state.get("sha256") == h
                    and not is_vanilla_active()
                ):
                    if not quiet:
                        print(f"[Mindy Mod] Modelo activo al día: '{model.name}' (SHA-256: {h[:8]}).")
                    return 0
            except Exception:
                pass

        print(f"[Mindy Mod] Detectado modelo custom en mods/mindy: '{model.name}'. Aplicando...")
        try:
            from validate_model import ModelValidator
            validator = ModelValidator(model)
            if not validator.validate():
                validator.print_report()
                print(f"[Mindy Mod] ⚠️ ADVERTENCIA: '{model.name}' tiene fallas de estándar. Revisa los errores arriba.\n", file=sys.stderr)
        except Exception:
            pass

        cmd = [sys.executable, str(TOOLS_DIR / "swap_model.py"), str(model), "--apply"]
        res = subprocess.run(cmd)
        if res.returncode == 0:
            ACTIVE_FILE.write_text(
                json.dumps(
                    {
                        "status": "custom",
                        "model_name": model.name,
                        "model_path": str(model.resolve()),
                        "sha256": h,
                        "updated_at": datetime.datetime.now().isoformat(),
                    },
                    indent=2,
                )
                + "\n",
                encoding="utf-8",
            )
            print(f"[Mindy Mod] ¡Modelo '{model.name}' aplicado con éxito (22 archivos actualizados)!")
            return 0
        else:
            print(f"[Mindy Mod] ERROR al compilar/aplicar '{model.name}'.", file=sys.stderr)
            return res.returncode

    else:
        # No model in mods/mindy/
        is_custom_recorded = False
        if ACTIVE_FILE.is_file():
            try:
                st = json.loads(ACTIVE_FILE.read_text(encoding="utf-8"))
                if st.get("status") == "custom":
                    is_custom_recorded = True
            except Exception:
                pass

        if is_custom_recorded or not is_vanilla_active():
            print("[Mindy Mod] No hay modelo en mods/mindy/ (removido). Restaurando Mindy original (vanilla)...")
            cmd = [sys.executable, str(TOOLS_DIR / "swap_model.py"), "--restore"]
            res = subprocess.run(cmd)
            if res.returncode == 0:
                ACTIVE_FILE.write_text(
                    json.dumps(
                        {
                            "status": "vanilla",
                            "updated_at": datetime.datetime.now().isoformat(),
                        },
                        indent=2,
                    )
                    + "\n",
                    encoding="utf-8",
                )
                print("[Mindy Mod] ¡Modelo original de Mindy restaurado con éxito a vanilla!")
                return 0
            else:
                print("[Mindy Mod] ERROR al restaurar modelo vanilla.", file=sys.stderr)
                return res.returncode
        else:
            if not quiet:
                print("[Mindy Mod] Modelo original (vanilla) activo.")
            return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="THAW Mindy Model Plug & Play Synchronizer")
    parser.add_argument("--status", action="store_true", help="Show current active model status")
    parser.add_argument("--quiet", "-q", action="store_true", help="Quiet mode (no output if already up-to-date)")
    args = parser.parse_args()

    if args.status:
        st = get_current_status()
        print("=== ESTADO DEL MODELO DE MINDY ===")
        print(f"  Archivo en mods/mindy/ : {st['model_in_folder'] or '(ninguno)'}")
        print(f"  Estado en extracted_iso: {'VANILLA ORIGINAL' if st['is_vanilla'] else 'CUSTOM MODIFICADO'}")
        if st["active_state"]:
            print(f"  Última sincronización : {st['active_state'].get('status', 'unknown').upper()} - {st['active_state'].get('model_name', '')}")
        return 0

    return sync(quiet=args.quiet)


if __name__ == "__main__":
    raise SystemExit(main())
