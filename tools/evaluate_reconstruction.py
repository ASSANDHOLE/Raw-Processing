"""Offline evaluation on prepared RAW context crops; no changes to app/runtime dependencies.

Usage: python tools/evaluate_reconstruction.py OUTPUT_FROM_RECONSTRUCTION_PROBE
Requires the downloaded, unmodified IPOL sources and research-only Python packages
under output/reconstruction-references. Both source archives are hashed in the report.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time

root = Path(__file__).resolve().parents[1]
refs = root / "output/reconstruction-references"
os.environ.setdefault("MPLCONFIGDIR", str(refs / "matplotlib-cache"))
sys.path.insert(0, str(refs / "python"))
sys.path.insert(0, str(refs / "ari/residual_demosaicking"))
import numpy as np
import cv2
from demosaic_ARI import demosaic_ARI

cv2.setNumThreads(8)
folder = Path(sys.argv[1]).resolve()
report = json.loads((folder / "report.json").read_text())
_, _, width, height = report["rect"]
matrix = np.asarray(report["camera_to_srgb"])
to2020 = np.array([[.627403896,.329283038,.043313066],
                  [.069097289,.919540395,.011362316],
                  [.016391439,.088013308,.895595253]])
to709 = np.linalg.inv(to2020)
mosaic = np.fromfile(folder / "mosaic.f32", dtype="<f4").reshape(height,width)
pattern = "".join("rgb"[c] for row in report["cfa"] for c in row)
measurements = {"pattern": pattern, "context": report["rect"], "evaluated_rim_exclusion": 96,
    "source_archives": {name: hashlib.sha256((refs / name).read_bytes()).hexdigest()
                        for name in ("ari.zip", "nonlocal.tar.gz")}}
start = time.perf_counter()
# Upstream expects 0..255 and clips there internally. Keep that behavior for evaluation.
ari = demosaic_ARI(np.repeat(mosaic[...,None],3,axis=2).astype(float)*255,pattern)/255
measurements["ari"] = {"crop_seconds": time.perf_counter()-start,
                        "internal_clamp": "Upstream 0..255 clamps retained; not HDR-qualified."}
rx, ry = pattern.index("r") % 2, pattern.index("r") // 2
start = time.perf_counter()
process = subprocess.run([str(refs/"nonlocal-probe.exe"),str(folder/"mosaic.f32"),
    str(folder/"nonlocal.camera32"),str(width),str(height),str(rx),str(ry)],
    check=True,text=True,capture_output=True)
nonlocal_rgb = np.fromfile(folder/"nonlocal.camera32",dtype="<f4").reshape(height,width,3)
measurements["nonlocal"] = {"crop_seconds":time.perf_counter()-start,
    "parameters":"beta automatic, epsilon 1e-8, M 13, halfL 1, search 10, patch 1, N 10; float mosaic scaled by 255",
    "stdout":process.stdout}
for name, camera in (("ari",ari),("nonlocal",nonlocal_rgb)):
    rgb=(camera @ matrix.T @ to2020.T)*report["scale"]
    if not np.isfinite(rgb).all(): raise ValueError(name+" produced nonfinite values")
    rgb.astype("<f4").tofile(folder/(name+".rgb32"))

# Diagnostic statistics: smaller color energy is NOT a quality score or ground truth.
methods=list(report["algorithms"])+["ari","nonlocal"]
images={name:np.fromfile(folder/(name+".rgb32"),dtype="<f4").reshape(height,width,3)[96:-96,96:-96]
        for name in methods}
for name,img in images.items():
    y=img @ np.array([.2627,.6780,.0593])
    chroma=img-y[...,None]
    blurred=cv2.GaussianBlur(chroma,(0,0),2)
    measurements.setdefault(name,{})["diagnostic"]={
        "chroma_high_frequency_rms":float(np.sqrt(np.mean((chroma-blurred)**2))),
        "luminance_mean":float(y.mean()),"minimum":float(img.min()),"maximum":float(img.max())}

(folder/"research.json").write_text(json.dumps(measurements,indent=2)+"\n")
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
exposure=1 if folder.name.startswith("building") else 4
fig,axes=plt.subplots(3,4,figsize=(16,12))
for ax,name in zip(axes.ravel(),methods):
    display=np.clip(images[name] @ to709.T * exposure,0,1)
    display=np.where(display<=.0031308,display*12.92,1.055*display**(1/2.4)-.055)
    ax.imshow(display,interpolation="nearest");ax.set_title(name.upper());ax.set_axis_off()
fig.suptitle(f"{folder.name} — common SDR diagnostic, exposure ×{exposure}; 96 px research context removed")
fig.tight_layout();fig.savefig(folder/"comparison.png",dpi=130);plt.close(fig)
(folder/"research.json").write_text(json.dumps(measurements,indent=2)+"\n")
print(json.dumps({k:v.get("crop_seconds") for k,v in measurements.items() if isinstance(v,dict) and "crop_seconds" in v}))
