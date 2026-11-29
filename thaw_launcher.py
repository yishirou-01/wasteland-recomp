#!/usr/bin/env python3
"""THAW Native Vulkan Port (v1.0.0) — Graphical Setup & Launcher (EN / ES).

Zero external Python dependencies (uses stdlib tkinter + tools/extract_xbox360_iso.py).
Provides visual ISO selection, live extraction progress, one-time default.xex SHA-256
verification, automatic ReXGlue SDK + THAW build, and 1-click Play / Mod Studio launch.
"""

from __future__ import annotations

import atexit
import hashlib
import os
import queue
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import tkinter as tk
import webbrowser
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tools"))
import extract_xbox360_iso as xdvdfs  # noqa: E402

EXPECTED_XEX_SHA256 = "83f1f335eaf616a1df08f678b5bde6e8044baec9fbbe5d1533fbda6279bbb549"
SDK_REPO = "https://github.com/rexglue/rexglue-sdk.git"
SDK_COMMIT = "c94f5ebdcb3c9d1a460ca48e04f9758448f8d518"

GAME_DATA = ROOT / "extracted_iso"
VERIFY_MARKER = GAME_DATA / ".thaw_verified"
SDK_SRC = ROOT / ".sdk_src" / "rexglue-sdk-src"
SDK_PREFIX = ROOT / "rexglue_sdk" / "linux-amd64"
THAW_BUILD = ROOT / "thaw_rexglue" / "build"
THAW_BIN = THAW_BUILD / "thaw"

# Colors (matching THAW F1 menu & Mod Studio)
BG = "#0d1117"
CARD = "#161b22"
CARD_BORDER = "#2a3241"
TEXT = "#eef2f7"
MUTED = "#8b949e"
ACCENT = "#f59e0b"
ACCENT_HOVER = "#fbbf24"
GREEN = "#22c55e"
RED = "#ef4444"
BTN_SEC = "#212836"
BTN_SEC_HOVER = "#2d3748"

STRINGS = {
    "title": ("THAW — Native Vulkan Launcher (v1.0.0)", "THAW — Lanzador Nativo Vulkan (v1.0.0)"),
    "subtitle": (
        "Tony Hawk's American Wasteland · 4K / 120 FPS · MSAA · SSAO · Bloom · Mod Studio",
        "Tony Hawk's American Wasteland · 4K / 120 FPS · MSAA · SSAO · Bloom · Mod Studio",
    ),
    "step1_title": ("1. Xbox 360 Game Data (One-Time Extraction)", "1. Datos del Juego Xbox 360 (Extracción Única)"),
    "step2_title": ("2. ReXGlue Native Vulkan SDK", "2. SDK Nativo Vulkan ReXGlue"),
    "step3_title": ("3. THAW Executable (Recompile & Build)", "3. Ejecutable THAW (Recompilar y Compilar)"),
    "iso_label": ("Xbox 360 ISO:", "ISO de Xbox 360:"),
    "iso_none": ("No ISO selected — click Browse...", "Ninguna ISO seleccionada — hacé clic en Buscar..."),
    "iso_done": ("Verified! You can safely delete or archive the .iso file.", "¡Verificado! Ya podés borrar o archivar el archivo .iso."),
    "browse": ("Browse ISO...", "Buscar ISO..."),
    "status_pending": ("Pending", "Pendiente"),
    "status_running": ("Working...", "Trabajando..."),
    "status_done": ("Ready", "Listo"),
    "status_error": ("Error", "Error"),
    "btn_install": ("⚡  Install & Setup THAW", "⚡  Instalar y Configurar THAW"),
    "btn_play": ("▶  Play THAW (4K / 120 FPS)", "▶  Jugar THAW (4K / 120 FPS)"),
    "btn_modstudio": ("🎨  Mod Studio", "🎨  Mod Studio"),
    "btn_rebuild": ("↻  Rebuild", "↻  Recompilar"),
    "log_title": ("Activity Log", "Registro de Actividad"),
    "hint_f1": (
        "Tip: Press F1 in-game for 4K, 120 FPS, MSAA, SSAO, Bloom, Ultrawide & EN/ES.",
        "Tip: Pulsá F1 en el juego para 4K, 120 FPS, MSAA, SSAO, Bloom, Ultrawide y EN/ES.",
    ),
    "err_no_iso": (
        "Please select your Xbox 360 ISO (USA, Europe — En,Fr,De,Es,It) first.",
        "Por favor seleccioná primero tu ISO de Xbox 360 (USA, Europe — En,Fr,De,Es,It).",
    ),
    "err_deps_title": ("Missing System Packages", "Faltan Paquetes del Sistema"),
    "done_popup": (
        "Setup complete! Click 'Play THAW' to launch the game.",
        "¡Instalación completa! Hacé clic en 'Jugar THAW' para iniciar el juego.",
    ),
}


class ThawLauncher(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.lang = "es" if (os.environ.get("LANG", "").lower().startswith("es")) else "en"
        self.busy = False
        self.log_queue: queue.Queue[tuple[str, object]] = queue.Queue()
        self.iso_path_var = tk.StringVar()

        self.title(self._t("title"))
        self.geometry("760x640")
        self.minsize(680, 560)
        self.configure(bg=BG)

        self._configure_styles()
        self.mod_studio_proc: subprocess.Popen[bytes] | None = None
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        atexit.register(self._stop_mod_studio)
        self._build_ui()
        self._auto_detect_iso()
        self._refresh_status()
        self.after(80, self._poll_queue)

    def _t(self, key: str) -> str:
        pair = STRINGS.get(key, (key, key))
        return pair[1] if self.lang == "es" else pair[0]

    def _configure_styles(self) -> None:
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure(
            "Amber.Horizontal.TProgressbar",
            troughcolor="#1f2633",
            background=ACCENT,
            bordercolor=CARD_BORDER,
            lightcolor=ACCENT,
            darkcolor=ACCENT,
            thickness=10,
        )

    def _build_ui(self) -> None:
        # Header
        hdr = tk.Frame(self, bg=BG, padx=20, pady=14)
        hdr.pack(fill="x")

        title_col = tk.Frame(hdr, bg=BG)
        title_col.pack(side="left", fill="x", expand=True)

        row1 = tk.Frame(title_col, bg=BG)
        row1.pack(anchor="w")
        tk.Label(
            row1, text="THAW", bg=ACCENT, fg="#0b0e14", font=("Sans", 11, "bold"), padx=8, pady=2
        ).pack(side="left")
        self.lbl_title = tk.Label(
            row1, text="  Native Vulkan Launcher", bg=BG, fg=TEXT, font=("Sans", 14, "bold")
        )
        self.lbl_title.pack(side="left")

        self.lbl_sub = tk.Label(
            title_col, text=self._t("subtitle"), bg=BG, fg=MUTED, font=("Sans", 9)
        )
        self.lbl_sub.pack(anchor="w", pady=(4, 0))

        # Language switcher [EN | ES]
        lang_frame = tk.Frame(hdr, bg=CARD, highlightbackground=CARD_BORDER, highlightthickness=1, padx=3, pady=3)
        lang_frame.pack(side="right", anchor="n")
        self.btn_en = tk.Button(
            lang_frame, text="EN", command=lambda: self._set_lang("en"),
            bd=0, relief="flat", font=("Sans", 9, "bold"), padx=8, pady=3, cursor="hand2"
        )
        self.btn_en.pack(side="left")
        self.btn_es = tk.Button(
            lang_frame, text="ES", command=lambda: self._set_lang("es"),
            bd=0, relief="flat", font=("Sans", 9, "bold"), padx=8, pady=3, cursor="hand2"
        )
        self.btn_es.pack(side="left", padx=(2, 0))

        # Cards container
        body = tk.Frame(self, bg=BG, padx=20)
        body.pack(fill="both", expand=True)

        # Step 1 Card (ISO + Extraction)
        c1 = self._make_card(body)
        r1 = tk.Frame(c1, bg=CARD)
        r1.pack(fill="x")
        self.lbl_s1 = tk.Label(r1, text=self._t("step1_title"), bg=CARD, fg=TEXT, font=("Sans", 10, "bold"))
        self.lbl_s1.pack(side="left")
        self.badge_s1 = tk.Label(r1, text="", bg=CARD, fg=MUTED, font=("Sans", 9, "bold"))
        self.badge_s1.pack(side="right")

        iso_row = tk.Frame(c1, bg=CARD)
        iso_row.pack(fill="x", pady=(8, 0))
        self.lbl_iso_val = tk.Label(
            iso_row, textvariable=self.iso_path_var, bg="#0d1117", fg=MUTED,
            anchor="w", padx=10, pady=6, font=("Sans", 9),
            highlightbackground=CARD_BORDER, highlightthickness=1
        )
        self.lbl_iso_val.pack(side="left", fill="x", expand=True)
        self.btn_browse = tk.Button(
            iso_row, text=self._t("browse"), command=self._browse_iso,
            bg=BTN_SEC, fg=TEXT, activebackground=BTN_SEC_HOVER, activeforeground=TEXT,
            bd=0, padx=12, pady=6, font=("Sans", 9, "bold"), cursor="hand2"
        )
        self.btn_browse.pack(side="right", padx=(8, 0))

        # Step 2 Card (SDK)
        c2 = self._make_card(body)
        r2 = tk.Frame(c2, bg=CARD)
        r2.pack(fill="x")
        self.lbl_s2 = tk.Label(r2, text=self._t("step2_title"), bg=CARD, fg=TEXT, font=("Sans", 10, "bold"))
        self.lbl_s2.pack(side="left")
        self.badge_s2 = tk.Label(r2, text="", bg=CARD, fg=MUTED, font=("Sans", 9, "bold"))
        self.badge_s2.pack(side="right")

        # Step 3 Card (THAW binary)
        c3 = self._make_card(body)
        r3 = tk.Frame(c3, bg=CARD)
        r3.pack(fill="x")
        self.lbl_s3 = tk.Label(r3, text=self._t("step3_title"), bg=CARD, fg=TEXT, font=("Sans", 10, "bold"))
        self.lbl_s3.pack(side="left")
        self.badge_s3 = tk.Label(r3, text="", bg=CARD, fg=MUTED, font=("Sans", 9, "bold"))
        self.badge_s3.pack(side="right")

        # Progress bar + status line
        prog_box = tk.Frame(body, bg=BG)
        prog_box.pack(fill="x", pady=(6, 4))
        self.lbl_progress = tk.Label(prog_box, text="", bg=BG, fg=ACCENT, font=("Sans", 9, "bold"), anchor="w")
        self.lbl_progress.pack(fill="x")
        self.progress = ttk.Progressbar(
            prog_box, style="Amber.Horizontal.TProgressbar", mode="determinate", maximum=100
        )
        self.progress.pack(fill="x", pady=(4, 0))

        # Action Buttons
        actions = tk.Frame(body, bg=BG)
        actions.pack(fill="x", pady=(10, 8))

        self.btn_primary = tk.Button(
            actions, text="", command=self._on_primary_click,
            bg=ACCENT, fg="#0b0e14", activebackground=ACCENT_HOVER, activeforeground="#0b0e14",
            bd=0, padx=18, pady=10, font=("Sans", 11, "bold"), cursor="hand2"
        )
        self.btn_primary.pack(side="left", fill="x", expand=True)

        self.btn_modstudio = tk.Button(
            actions, text=self._t("btn_modstudio"), command=self._launch_mod_studio,
            bg=BTN_SEC, fg=TEXT, activebackground=BTN_SEC_HOVER, activeforeground=TEXT,
            bd=0, padx=14, pady=10, font=("Sans", 10, "bold"), cursor="hand2"
        )
        self.btn_modstudio.pack(side="left", padx=(8, 0))

        self.btn_rebuild = tk.Button(
            actions, text=self._t("btn_rebuild"), command=lambda: self._start_setup(force_rebuild=True),
            bg=BTN_SEC, fg=MUTED, activebackground=BTN_SEC_HOVER, activeforeground=TEXT,
            bd=0, padx=12, pady=10, font=("Sans", 9, "bold"), cursor="hand2"
        )
        self.btn_rebuild.pack(side="left", padx=(8, 0))

        # Log area
        self.lbl_log = tk.Label(body, text=self._t("log_title"), bg=BG, fg=MUTED, font=("Sans", 9, "bold"), anchor="w")
        self.lbl_log.pack(fill="x", pady=(4, 2))

        log_wrap = tk.Frame(body, bg=CARD_BORDER, padx=1, pady=1)
        log_wrap.pack(fill="both", expand=True)
        self.txt_log = tk.Text(
            log_wrap, bg="#0a0d12", fg="#c9d1d9", font=("Monospace", 9),
            bd=0, relief="flat", wrap="word", state="disabled", height=10, padx=8, pady=6
        )
        scroll = tk.Scrollbar(log_wrap, command=self.txt_log.yview)
        self.txt_log.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.txt_log.pack(side="left", fill="both", expand=True)

        # Footer tip
        self.lbl_hint = tk.Label(self, text=self._t("hint_f1"), bg=BG, fg=MUTED, font=("Sans", 8), pady=8)
        self.lbl_hint.pack(fill="x")

        self._update_lang_buttons()

    def _make_card(self, parent: tk.Widget) -> tk.Frame:
        outer = tk.Frame(parent, bg=CARD, highlightbackground=CARD_BORDER, highlightthickness=1, padx=14, pady=10)
        outer.pack(fill="x", pady=(0, 8))
        return outer

    def _update_lang_buttons(self) -> None:
        if self.lang == "en":
            self.btn_en.configure(bg=ACCENT, fg="#0b0e14")
            self.btn_es.configure(bg=CARD, fg=MUTED)
        else:
            self.btn_es.configure(bg=ACCENT, fg="#0b0e14")
            self.btn_en.configure(bg=CARD, fg=MUTED)

    def _set_lang(self, lang: str) -> None:
        self.lang = lang
        self.title(self._t("title"))
        self.lbl_sub.configure(text=self._t("subtitle"))
        self.lbl_s1.configure(text=self._t("step1_title"))
        self.lbl_s2.configure(text=self._t("step2_title"))
        self.lbl_s3.configure(text=self._t("step3_title"))
        self.btn_browse.configure(text=self._t("browse"))
        self.btn_modstudio.configure(text=self._t("btn_modstudio"))
        self.btn_rebuild.configure(text=self._t("btn_rebuild"))
        self.lbl_log.configure(text=self._t("log_title"))
        self.lbl_hint.configure(text=self._t("hint_f1"))
        self._update_lang_buttons()
        self._refresh_status()

    def _auto_detect_iso(self) -> None:
        if VERIFY_MARKER.is_file():
            self.iso_path_var.set(self._t("iso_done"))
            return
        isos = sorted(ROOT.glob("*.iso")) + sorted(ROOT.glob("*.ISO"))
        if isos:
            self.iso_path_var.set(str(isos[0]))
        else:
            self.iso_path_var.set(self._t("iso_none"))

    def _browse_iso(self) -> None:
        if self.busy:
            return
        path = filedialog.askopenfilename(
            title="Select THAW Xbox 360 ISO",
            initialdir=str(ROOT),
            filetypes=[("Xbox 360 ISO", "*.iso *.ISO"), ("All files", "*.*")],
        )
        if path:
            self.iso_path_var.set(path)

    def _is_ready(self) -> tuple[bool, bool, bool]:
        s1 = VERIFY_MARKER.is_file() and (GAME_DATA / "default.xex").is_file()
        s2 = (SDK_PREFIX / "lib" / "librexgpu-nativerd.so").is_file() and (SDK_PREFIX / "bin" / "rexglue").is_file()
        s3 = THAW_BIN.is_file() and os.access(THAW_BIN, os.X_OK)
        return s1, s2, s3

    def _set_badge(self, lbl: tk.Label, state: str) -> None:
        if state == "done":
            lbl.configure(text=f"✓  {self._t('status_done')}", fg=GREEN)
        elif state == "running":
            lbl.configure(text=f"⟳  {self._t('status_running')}", fg=ACCENT)
        elif state == "error":
            lbl.configure(text=f"✗  {self._t('status_error')}", fg=RED)
        else:
            lbl.configure(text=f"○  {self._t('status_pending')}", fg=MUTED)

    def _refresh_status(self) -> None:
        s1, s2, s3 = self._is_ready()
        if not self.busy:
            self._set_badge(self.badge_s1, "done" if s1 else "pending")
            self._set_badge(self.badge_s2, "done" if s2 else "pending")
            self._set_badge(self.badge_s3, "done" if s3 else "pending")
        if s1:
            self.iso_path_var.set(self._t("iso_done"))
            self.lbl_iso_val.configure(fg=GREEN)
        else:
            self.lbl_iso_val.configure(fg=TEXT if Path(self.iso_path_var.get()).is_file() else MUTED)

        all_ready = s1 and s2 and s3
        self.btn_primary.configure(
            text=self._t("btn_play") if all_ready else self._t("btn_install"),
            state="disabled" if self.busy else "normal",
        )
        self.btn_browse.configure(state="disabled" if self.busy else "normal")
        self.btn_rebuild.configure(state="disabled" if self.busy else "normal")
        self.btn_modstudio.configure(state="normal" if (s1 and not self.busy) else "disabled")

    def _append_log(self, text: str) -> None:
        self.txt_log.configure(state="normal")
        self.txt_log.insert("end", text + "\n")
        self.txt_log.see("end")
        self.txt_log.configure(state="disabled")

    def _poll_queue(self) -> None:
        try:
            while True:
                kind, payload = self.log_queue.get_nowait()
                if kind == "log":
                    self._append_log(str(payload))
                elif kind == "progress":
                    pct, msg = payload
                    self.lbl_progress.configure(text=msg)
                    if pct is None:
                        if str(self.progress["mode"]) != "indeterminate":
                            self.progress.configure(mode="indeterminate")
                            self.progress.start(12)
                    else:
                        if str(self.progress["mode"]) != "determinate":
                            self.progress.stop()
                            self.progress.configure(mode="determinate")
                        self.progress["value"] = pct
                elif kind == "badge":
                    step, st = payload
                    lbl = {1: self.badge_s1, 2: self.badge_s2, 3: self.badge_s3}[step]
                    self._set_badge(lbl, st)
                elif kind == "done":
                    ok, err_msg = payload
                    self.progress.stop()
                    self.progress.configure(mode="determinate", value=100 if ok else 0)
                    self.busy = False
                    self._refresh_status()
                    if ok:
                        self.lbl_progress.configure(text=self._t("done_popup"), fg=GREEN)
                    else:
                        self.lbl_progress.configure(text=f"Error: {err_msg}", fg=RED)
                        messagebox.showerror("THAW Setup", err_msg)
        except queue.Empty:
            pass
        self.after(80, self._poll_queue)

    def _on_primary_click(self) -> None:
        s1, s2, s3 = self._is_ready()
        if s1 and s2 and s3:
            self._launch_game()
        else:
            self._start_setup(force_rebuild=False)

    def _stop_mod_studio(self) -> None:
        proc = self.mod_studio_proc
        self.mod_studio_proc = None
        if proc is None or proc.poll() is not None:
            return
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except OSError:
            try:
                proc.terminate()
            except OSError:
                pass
        try:
            proc.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass

    def _on_close(self) -> None:
        self._stop_mod_studio()
        self.destroy()

    def _launch_game(self) -> None:
        self._stop_mod_studio()
        self._append_log("[THAW] Launching game...")
        subprocess.Popen([str(ROOT / "play_thaw_rexglue.sh")], cwd=str(ROOT))
        self.after(600, self.destroy)

    def _launch_mod_studio(self) -> None:
        port = int(os.environ.get("THAW_STUDIO_PORT", "8765"))
        url = f"http://127.0.0.1:{port}"
        if self.mod_studio_proc is None or self.mod_studio_proc.poll() is not None:
            self._append_log(f"[THAW] Starting Mod Studio at {url} ...")
            self.mod_studio_proc = subprocess.Popen(
                [str(ROOT / "thaw_mod_studio.sh")],
                cwd=str(ROOT),
                start_new_session=True,
            )
        else:
            self._append_log(f"[THAW] Opening Mod Studio at {url} ...")

        def _open_when_ready() -> None:
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline:
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=0.25):
                        break
                except OSError:
                    time.sleep(0.2)
            try:
                if not webbrowser.open(url):
                    if shutil.which("xdg-open"):
                        subprocess.Popen(["xdg-open", url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            except Exception:
                pass

        threading.Thread(target=_open_when_ready, daemon=True).start()

    def _check_dependencies(self) -> list[str]:
        missing: list[str] = []
        for cmd in ("git", "cmake", "ninja", "clang", "clang++", "pkg-config"):
            if shutil.which(cmd) is None:
                missing.append(cmd)
        if shutil.which("pkg-config"):
            for lib in ("libavformat", "libavcodec", "libswresample", "libavutil", "openssl", "zlib"):
                if subprocess.run(["pkg-config", "--exists", lib], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode != 0:
                    missing.append(f"{lib}-dev")
        return missing

    def _start_setup(self, force_rebuild: bool = False) -> None:
        if self.busy:
            return
        s1, _, _ = self._is_ready()
        iso_candidate = Path(self.iso_path_var.get())
        if not s1 and not (GAME_DATA / "default.xex").is_file() and not iso_candidate.is_file():
            messagebox.showwarning("THAW Setup", self._t("err_no_iso"))
            return

        missing = self._check_dependencies()
        if missing:
            msg = (
                "Missing required system packages:\n  - " + "\n  - ".join(missing) + "\n\n"
                "Fedora:\n  sudo dnf install git cmake ninja-build clang python3 pkgconf-pkg-config ffmpeg-free-devel openssl-devel zlib-devel vulkan-loader-devel SDL3-devel\n\n"
                "Ubuntu/Debian:\n  sudo apt install git cmake ninja-build clang python3 pkg-config libavformat-dev libavcodec-dev libswresample-dev libavutil-dev libssl-dev zlib1g-dev libvulkan-dev\n\n"
                "Arch:\n  sudo pacman -S git cmake ninja clang python pkgconf ffmpeg openssl zlib vulkan-icd-loader"
            )
            self._append_log(msg)
            messagebox.showerror(self._t("err_deps_title"), msg)
            return

        self.busy = True
        self.lbl_progress.configure(fg=ACCENT)
        self._refresh_status()
        threading.Thread(
            target=self._run_setup_worker,
            args=(iso_candidate, force_rebuild),
            daemon=True,
        ).start()

    def _run_cmd(self, cmd: list[str], cwd: Path | None = None) -> None:
        self.log_queue.put(("log", "$ " + " ".join(str(c) for c in cmd)))
        proc = subprocess.Popen(
            cmd,
            cwd=str(cwd or ROOT),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        assert proc.stdout is not None
        for line in proc.stdout:
            s = line.rstrip()
            if s:
                self.log_queue.put(("log", s))
        rc = proc.wait()
        if rc != 0:
            raise RuntimeError(f"Command failed (exit {rc}): {' '.join(cmd[:3])}")

    def _run_setup_worker(self, iso_path: Path, force_rebuild: bool) -> None:
        try:
            s1, s2, s3 = self._is_ready()

            # ---- Step 1: Extract ISO (pure Python XDVDFS) & Verify default.xex ONCE ----
            if not s1:
                self.log_queue.put(("badge", (1, "running")))
                xex_path = GAME_DATA / "default.xex"
                if not xex_path.is_file():
                    self.log_queue.put(("log", f"[1/3] Extracting Xbox 360 ISO: {iso_path.name}"))
                    # Clean any stale AUDIO_TS/VIDEO_TS from previous 7z attempts
                    for bad in ("AUDIO_TS", "VIDEO_TS"):
                        bp = GAME_DATA / bad
                        if bp.exists():
                            shutil.rmtree(bp, ignore_errors=True)

                    def on_prog(done_f: int, tot_f: int, done_b: int, tot_b: int, cur: str) -> None:
                        pct = (done_b * 100.0 / tot_b) if tot_b else 100.0
                        mb_d = done_b / (1024 * 1024)
                        mb_t = tot_b / (1024 * 1024)
                        self.log_queue.put((
                            "progress",
                            (pct, f"[1/3] Extracting ISO: {pct:.0f}% ({done_f}/{tot_f} files · {mb_d:.0f}/{mb_t:.0f} MB)"),
                        ))

                    files, nbytes = xdvdfs.extract_iso(iso_path, GAME_DATA, on_prog)
                    self.log_queue.put(("log", f"[1/3] Extracted {files} files ({nbytes / (1024*1024):.1f} MB)."))

                if not xex_path.is_file():
                    raise RuntimeError("default.xex not found after extraction! Is this a valid THAW Xbox 360 ISO?")

                self.log_queue.put(("progress", (None, "[1/3] Verifying default.xex SHA-256...")))
                actual = hashlib.sha256(xex_path.read_bytes()).hexdigest()
                if actual != EXPECTED_XEX_SHA256:
                    raise RuntimeError(
                        f"default.xex SHA-256 mismatch!\nExpected: {EXPECTED_XEX_SHA256}\nActual:   {actual}\n"
                        "Required: Tony Hawk's American Wasteland (USA, Europe) (En,Fr,De,Es,It) [415607D4]"
                    )
                VERIFY_MARKER.write_text(f"sha256={actual}\n", encoding="utf-8")
                self.log_queue.put(("log", "[1/3] Verification PASSED! You can now delete/archive the .iso file."))
                self.log_queue.put(("badge", (1, "done")))

            # ---- Step 2: Build Patched ReXGlue SDK ----
            if force_rebuild or not s2:
                self.log_queue.put(("badge", (2, "running")))
                self.log_queue.put(("progress", (None, "[2/3] Building ReXGlue Native Vulkan SDK (one-time, ~2-4 min)...")))
                (ROOT / ".sdk_src").mkdir(parents=True, exist_ok=True)
                if not (SDK_SRC / ".git").is_dir():
                    self._run_cmd(["git", "clone", SDK_REPO, str(SDK_SRC)])
                self._run_cmd(["git", "-C", str(SDK_SRC), "checkout", "--force", SDK_COMMIT])
                self._run_cmd(["git", "-C", str(SDK_SRC), "reset", "--hard", SDK_COMMIT])
                self._run_cmd(["git", "-C", str(SDK_SRC), "clean", "-fd", "--exclude=build", "--exclude=out"])
                self._run_cmd(["git", "-C", str(SDK_SRC), "submodule", "update", "--init", "--recursive"])
                self._run_cmd(["git", "-C", str(SDK_SRC), "apply", str(ROOT / "sdk_patch" / "thaw-sdk-full.patch")])

                self._run_cmd([
                    "cmake", "-S", str(SDK_SRC), "-B", str(SDK_SRC / "build"), "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
                    "-DCMAKE_C_COMPILER=clang",
                    "-DCMAKE_CXX_COMPILER=clang++",
                    "-DCMAKE_CXX_FLAGS=-mssse3 -msse4.1 -Wno-nontrivial-memcall -Wno-unused-parameter -Wno-pessimizing-move -Wno-reorder-ctor -Wno-ignored-qualifiers -Wno-bitwise-op-parentheses",
                    f"-DCMAKE_INSTALL_PREFIX={SDK_PREFIX}",
                ])
                self._run_cmd(["cmake", "--build", str(SDK_SRC / "build"), f"-j{os.cpu_count() or 4}"])
                self._run_cmd(["cmake", "--install", str(SDK_SRC / "build"), "--prefix", str(SDK_PREFIX)])

                bin_dir = SDK_PREFIX / "bin"
                bin_dir.mkdir(parents=True, exist_ok=True)
                for cand in (SDK_SRC / "out" / "linux-amd64" / "rexgluerd", SDK_SRC / "out" / "linux-amd64" / "rexglue"):
                    if cand.is_file():
                        shutil.copy2(cand, bin_dir / "rexglue")
                        os.chmod(bin_dir / "rexglue", 0o755)
                        break

                lib_dir = SDK_PREFIX / "lib"
                lib_dir.mkdir(parents=True, exist_ok=True)
                for so in ("librexgpu-nativerd.so", "librexgpu-xenosrd.so", "librexruntimerd.so", "libTracyClientrd.so"):
                    for cand in (SDK_SRC / "out" / "linux-amd64" / so, SDK_PREFIX / "lib64" / so):
                        if cand.is_file():
                            shutil.copy2(cand, lib_dir / so)
                            break
                self.log_queue.put(("badge", (2, "done")))

            # ---- Step 3: Recompile default.xex, Patch & Build THAW ----
            if force_rebuild or not s3:
                self.log_queue.put(("badge", (3, "running")))
                self.log_queue.put(("progress", (None, "[3/3] Recompiling default.xex & building THAW...")))
                if not (ROOT / "thaw_rexglue" / "generated" / "default" / "sources.cmake").is_file():
                    self._run_cmd([str(SDK_PREFIX / "bin" / "rexglue"), "codegen", str(ROOT / "thaw_rexglue" / "thaw_manifest.toml")])
                self._run_cmd([
                    sys.executable,
                    str(ROOT / "thaw_rexglue" / "apply_recomp_patches.py"),
                    str(ROOT / "thaw_rexglue" / "generated" / "default"),
                ])
                self._run_cmd([
                    "cmake", "-S", str(ROOT / "thaw_rexglue"), "-B", str(THAW_BUILD), "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
                    "-DCMAKE_CXX_COMPILER=clang++",
                    "-DCMAKE_CXX_FLAGS=-mssse3 -msse4.1",
                    f"-DCMAKE_PREFIX_PATH={SDK_PREFIX}",
                ])
                self._run_cmd(["cmake", "--build", str(THAW_BUILD), f"-j{os.cpu_count() or 4}"])
                for so in (SDK_PREFIX / "lib").glob("*.so"):
                    dst = THAW_BUILD / so.name
                    if dst.exists() or dst.is_symlink():
                        dst.unlink()
                    dst.symlink_to(so)
                self.log_queue.put(("badge", (3, "done")))

            self.log_queue.put(("done", (True, "")))
        except Exception as exc:
            self.log_queue.put(("log", f"[ERROR] {exc}"))
            self.log_queue.put(("done", (False, str(exc))))


if __name__ == "__main__":
    app = ThawLauncher()
    app.mainloop()
