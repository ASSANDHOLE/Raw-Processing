"""Development-only, pixel-exact comparison of the reference metal grille.
Requires Pillow; the native rawdev executable performs float EXR decoding and the
explicit SDR conversion. No RAW file or EXR is modified.
"""
import argparse
import json
import subprocess
from pathlib import Path
from PIL import Image, ImageDraw

parser = argparse.ArgumentParser()
parser.add_argument("--directory", required=True, type=Path)
parser.add_argument("--output", required=True, type=Path)
parser.add_argument("--exe", type=Path, default=Path("build/windows-msvc/Release/rawdev.exe"))
args = parser.parse_args()
if args.output.exists():
    raise SystemExit("Use a new comparison output directory")
report = json.loads((args.directory / "report.json").read_text(encoding="utf-8-sig"))
raw = report["raw"]
width, height, flip = raw["width"], raw["height"], raw["orientation_libraw"]
if raw["camera_model"] != "ILCE-7CM2" or (width,height,flip) != (7028,4688,5):
    raise SystemExit("This fixture region expects the recorded Sony dimensions and orientation")
sensor_x, sensor_y, sensor_w, sensor_h = 4528, 2300, 500, 700
args.output.mkdir(parents=True)
images = []
for name in ("amaze", "rcd", "lmmse"):
    path = args.directory / f"{name}.exr"
    if not path.exists():
        continue
    ppm = args.output / f"{name}.ppm"
    subprocess.run([str(args.exe.resolve()), "crop", str(path.resolve()), str(ppm.resolve()),
                    str(sensor_x), str(sensor_y), str(sensor_w), str(sensor_h)], check=True)
    image = Image.open(ppm).transpose(Image.Transpose.ROTATE_90).convert("RGB")
    image.save(args.output / f"{name}-100.png")
    images.append((name, image))
if not images:
    raise SystemExit("No reconstruction EXRs found")
for scale in (1,2):
    # 200% detail selects the thin bars at oriented coordinates (2490,2090),
    # then duplicates pixels. It is not an interpolated or sharpened preview.
    w,h = (700,500) if scale == 1 else (512,512)
    sheet = Image.new("RGB",(w*len(images),h+32),"#202020")
    draw = ImageDraw.Draw(sheet)
    for i,(name,image) in enumerate(images):
        if scale == 2:
            image = image.crop((190,90,446,346)).resize((512,512),Image.Resampling.NEAREST)
        sheet.paste(image,(i*w,32))
        draw.text((i*w+8,8),f"{name.upper()} | {scale*100}% | shared SDR transform",fill="white")
    sheet.save(args.output / f"comparison-{scale*100}.png")
provenance = {
    "fixture":"Building_In_Sunset.ARW",
    "display_rectangle":[2300,2000,3000,2500],
    "display_detail_rectangle":[2490,2090,2746,2346],
    "sensor_rectangle_xywh":[sensor_x,sensor_y,sensor_w,sensor_h],
    "orientation_libraw":flip,
    "algorithms":[name for name,_ in images],
    "highlight_recovery":report.get("highlight_recovery","none"),
    "scale_200":"nearest-neighbor pixel replication",
    "note":"Diagnostic SDR crops; compare the float EXRs for unclipped scene values."
}
(args.output/"region.json").write_text(json.dumps(provenance,indent=2)+"\n",encoding="utf-8")
print(args.output / "comparison-100.png")
print(args.output / "comparison-200.png")
