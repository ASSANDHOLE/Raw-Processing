"""Translate the editor's existing HLSL compute kernels into embeddable Metal source."""
import re
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

root, destination = map(Path, sys.argv[1:3])
glslang, cross = sys.argv[3:5]
def shader(file):
    parts = re.findall(r'R"hlsl\((.*?)\)hlsl"', (root / file).read_text(), flags=re.S)
    if not parts:
        raise ValueError(f"No shader in {file}")
    return "\n".join(parts)

develop = shader("src/gui/gpu_shaders.hpp") + shader("src/gui/gpu_masks.hpp") + shader("src/gui/patch_denoise_shader.hpp")
# D3D separates UAV and SRV registers. Metal uses one namespace per resource type.
optics = shader("src/platform/windows/optics_shader.hpp").replace("register(u0)", "register(u7)")
kernels = ("patch_guide_main", "patch_match_main", "patch_band_main", "opponent_main", "noise_main", "detail_blur_main", "detail_combine_main", "blotch_main",
           "color_main", "mask_blend_main", "mask_exclude_main", "mask_protect_main", "mask_main", "curve_probe_main")
parts = ['#pragma once', 'namespace rawdev::gui::metal_sources {', 'struct Source { const char *name, *code; };',
         'inline constexpr Source kernels[] = {']
with TemporaryDirectory() as directory:
    tmp = Path(directory)
    for source, entries in [("#define RAWDEV_METAL_TILE\n" + develop.replace("register(u2)", "register(u6)"), kernels), ("#define RAWDEV_PACKED_GLOBAL\n" + develop, ("packed_color_main", "pack_detail_main")),
                            (optics, ("prepare","warp"))]:
        hlsl, spv, msl = (tmp / n for n in ("compute.hlsl","compute.spv","compute.metal"))
        hlsl.write_text(source)
        for entry in entries:
            subprocess.run([glslang,"-D","-V","--target-env","vulkan1.1","--hlsl-offsets","--shift-UBO-binding","comp","8",
                            "-S","comp","-e",entry,str(hlsl),"-o",str(spv)],check=True)
            subprocess.run([cross,str(spv),"--msl","--msl-version","21000","--msl-decoration-binding","--output",str(msl)],check=True)
            parts.append('{"'+entry+'",R"rawmetal('+msl.read_text()+')rawmetal"},')
parts.extend(['};','}'])
destination.parent.mkdir(parents=True,exist_ok=True)
destination.write_text("\n".join(parts)+"\n")
