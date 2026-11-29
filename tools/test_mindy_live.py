#!/usr/bin/env python3
"""
Live In-Game Verification of Mindy (Ronda 18).
Navigates through Story Mode into Hollywood, capturing Mindy during:
1. Active In-Engine Dialogue (igc_mindy / story intro)
2. Live Gameplay (standing in Hollywood)
Automatically validates Mindy's presence in the frame via color clustering.
"""
import os
import subprocess
import time
from pathlib import Path
import numpy as np
from PIL import Image

WORKSPACE = Path("/mnt/Almacenamiento/juegos/THAW")
OUT = WORKSPACE / "tools/out"
LOG = OUT / "livetest_r18_gameplay.log"
SHOT_DIALOGUE = OUT / "mindy_r18_dialogue.png"
SHOT_GAMEPLAY = OUT / "mindy_r18_gameplay.png"

def run_uinput(cmd: str):
    subprocess.run([str(WORKSPACE / "scripts/uinput_keys"), cmd], check=False)

def capture_screenshot(out_path: Path):
    raw_path = out_path.with_name(out_path.stem + "_raw.png")
    subprocess.run(["spectacle", "-b", "-n", "-o", str(raw_path)], check=False)
    if raw_path.is_file():
        im = Image.open(raw_path)
        # If dual-monitor (3840x1080), crop the right monitor where game runs
        if im.size[0] > 1920:
            right_im = im.crop((im.size[0] - 1920, 0, im.size[0], 1080))
            right_im.save(out_path)
        else:
            im.save(out_path)
        print(f"Captured {out_path} ({Image.open(out_path).size})")
    else:
        print(f"Warning: spectacle failed to create {raw_path}")

def verify_mindy_signature(image_path: Path) -> dict:
    if not image_path.is_file():
        return {"pass": False, "reason": "File does not exist"}
    im = Image.open(image_path).convert("RGB")
    arr = np.array(im, dtype=np.int32)
    r, g, b = arr[:, :, 0], arr[:, :, 1], arr[:, :, 2]

    # 1. White top: bright neutral white
    white_top = (r > 190) & (g > 190) & (b > 190) & (np.abs(r - g) < 25) & (np.abs(g - b) < 25)
    white_top_count = int(np.sum(white_top))

    # 2. Red/burgundy hair highlights: prominent red with low green/blue
    red_hair = (r > 90) & (g < 65) & (b < 65) & (r > (g + 25))
    red_hair_count = int(np.sum(red_hair))

    # 3. Fair skin tone
    skin = (r > 160) & (g > 110) & (g < 190) & (b > 90) & (b < 170) & (r > g) & (g > b)
    skin_count = int(np.sum(skin))

    # 4. Plaid skirt red
    plaid_red = (r > 110) & (g < 55) & (b < 55)
    plaid_count = int(np.sum(plaid_red))

    # Mindy is confirmed present if at least white top, red hair/skirt, and skin are all detected in significant clusters
    has_mindy = (white_top_count > 500) and (red_hair_count > 200 or plaid_count > 200) and (skin_count > 500)

    res = {
        "pass": has_mindy,
        "white_top_pixels": white_top_count,
        "red_hair_pixels": red_hair_count,
        "plaid_red_pixels": plaid_count,
        "skin_pixels": skin_count,
    }
    return res

def main():
    subprocess.run(["pkill", "-x", "thaw"], check=False)
    time.sleep(1)

    print("Launching THAW ReXGlue...")
    env = os.environ.copy()
    game_proc = subprocess.Popen(
        [
            str(WORKSPACE / "play_thaw_rexglue.sh"),
            "--gpu_plugin=native",
            "--thaw_skip_intro=true",
            "--thaw_fps_overlay=true",
            f"--log_file={LOG}",
            "--log_level=info",
        ],
        cwd=str(WORKSPACE),
        env=env,
    )

    try:
        print("Waiting 9s for Title screen...")
        time.sleep(9)

        print("Pressing Enter (Title -> Main Menu)...")
        run_uinput("enter")
        time.sleep(2)

        print("Pressing Space (Main Menu -> Story Mode)...")
        run_uinput("space")
        time.sleep(3)

        print("Pressing Space (Story Options -> Start New Story Mode)...")
        run_uinput("space")
        time.sleep(3)

        print("Pressing Space (Normal Difficulty -> Begin)...")
        run_uinput("space")
        time.sleep(3)

        print("Skipping comic intro...")
        run_uinput("space")
        time.sleep(2)
        run_uinput("space")
        time.sleep(2)
        run_uinput("enter")

        print("Waiting 24s for Hollywood to load...")
        time.sleep(24)

        print("Confirming skater selection...")
        run_uinput("space")
        time.sleep(4)

        # Dialogue scene with Mindy plays here!
        print("Capturing Mindy in Dialogue Scene...")
        capture_screenshot(SHOT_DIALOGUE)
        sig_diag = verify_mindy_signature(SHOT_DIALOGUE)
        print("Dialogue signature check:", sig_diag)

        # Advance dialogue into free gameplay
        print("Advancing dialogue into gameplay...")
        for _ in range(6):
            run_uinput("space")
            time.sleep(1.5)

        time.sleep(4)

        # In Hollywood free skating, Mindy stands near player
        print("Capturing Mindy in Live Gameplay...")
        capture_screenshot(SHOT_GAMEPLAY)
        sig_game = verify_mindy_signature(SHOT_GAMEPLAY)
        print("Gameplay signature check:", sig_game)

    finally:
        print("Stopping game...")
        game_proc.terminate()
        try:
            game_proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            game_proc.kill()
        subprocess.run(["pkill", "-x", "thaw"], check=False)

    print("Live test complete.")

if __name__ == "__main__":
    main()
