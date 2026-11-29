#!/usr/bin/env python3
import sys
import os
import glob
import json
import numpy as np
from PIL import Image

def analyze_frames(image_paths, output_json=None):
    results = []
    artifact_count = 0

    for path in sorted(image_paths):
        if not os.path.exists(path):
            continue
        try:
            im = Image.open(path).convert("RGB")
        except Exception as e:
            continue

        w, h = im.size
        # Center skater crop 600x600 if full 1920x1080, else whole image if already cropped
        if w >= 1280 and h >= 720:
            cx, cy = w // 2, h // 2
            crop_box = (cx - 300, cy - 300, cx + 300, cy + 300)
            skater_crop = im.crop(crop_box)
        else:
            skater_crop = im

        arr = np.array(skater_crop)
        # Black pixel condition: R<10, G<10, B<10
        black_mask = (arr[:, :, 0] < 10) & (arr[:, :, 1] < 10) & (arr[:, :, 2] < 10)
        black_pixels = int(np.sum(black_mask))

        # Bounding box of black pixels within crop
        y_indices, x_indices = np.where(black_mask)
        if len(x_indices) > 0:
            min_x, max_x = int(np.min(x_indices)), int(np.max(x_indices))
            min_y, max_y = int(np.min(y_indices)), int(np.max(y_indices))
            bbox_area = int((max_x - min_x + 1) * (max_y - min_y + 1))
            bbox = [min_x, min_y, max_x, max_y]
        else:
            bbox_area = 0
            bbox = [0, 0, 0, 0]

        # Artifact criterion: > 500 pure black pixels in skater region
        is_artifact = (black_pixels >= 500)
        if is_artifact:
            artifact_count += 1

        results.append({
            "file": os.path.basename(path),
            "black_pixels": black_pixels,
            "bbox": bbox,
            "bbox_area": bbox_area,
            "verdict": "ARTIFACT" if is_artifact else "CLEAN"
        })

    total = len(results)
    rate = (artifact_count / total) if total > 0 else 0.0

    summary = {
        "total_frames": total,
        "artifact_frames": artifact_count,
        "clean_frames": total - artifact_count,
        "artifact_rate": rate,
        "details": results
    }

    if output_json:
        os.makedirs(os.path.dirname(output_json) or ".", exist_ok=True)
        with open(output_json, "w") as f:
            json.dump(summary, f, indent=2)

    return summary

if __name__ == "__main__":
    if len(sys.argv) > 1:
        pattern = sys.argv[1]
        out_json = sys.argv[2] if len(sys.argv) > 2 else None
        files = glob.glob(pattern)
        summary = analyze_frames(files, out_json)
        print(f"Evaluated {summary['total_frames']} frames: {summary['artifact_frames']} ARTIFACT, {summary['clean_frames']} CLEAN (Rate: {summary['artifact_rate']*100:.1f}%)")
        for d in summary["details"]:
            print(f"  {d['file']}: black={d['black_pixels']} bbox={d['bbox']} -> {d['verdict']}")
    else:
        print("Usage: detect_geometry_artifact.py <pattern> [output_json]")
