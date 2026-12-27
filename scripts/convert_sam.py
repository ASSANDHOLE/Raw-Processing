"""Convert the verified Transformers SAM fixture directly to a native ML Program."""
import argparse
import hashlib
import json
from pathlib import Path

import coremltools as ct
import numpy as np
import torch
from transformers import Sam2Model


class Encoder(torch.nn.Module):
    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, image):
        return tuple(self.model.get_image_embeddings(image))


class Decoder(torch.nn.Module):
    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, feature0, feature1, embedding, points, labels):
        out = self.model(image_embeddings=[feature0, feature1, embedding], input_points=points,
                         input_labels=labels, multimask_output=True)
        return out.pred_masks, out.iou_scores


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("graph", choices=["encoder", "decoder"])
    parser.add_argument("model_dir", type=Path, help="pinned config.json and verified model.safetensors")
    parser.add_argument("output", type=Path, help="new .mlpackage path")
    parser.add_argument("--fixed-position-grid", action="store_true",
                        help="precompute the original bicubic position embedding for the fixed 1024 input")
    parser.add_argument("--fixed-points", type=int, choices=range(1,129), metavar="N",
                        help="specialize the decoder to one prompt count for device-placement experiments")
    args = parser.parse_args()
    if args.output.exists():
        raise FileExistsError(args.output)
    path = args.model_dir / "model.safetensors"
    manifest = Path(__file__).resolve().parents[1] / "assets/sam2-base-plus/manifest.json"
    with path.open("rb") as f:
        if path.stat().st_size != 323476296 or hashlib.file_digest(f, "sha256").hexdigest() != json.loads(manifest.read_text())["weights_sha256"]:
            raise ValueError("Weight file failed verification")
    torch.set_num_threads(2)
    torch.manual_seed(47)
    model, loading = Sam2Model.from_pretrained(args.model_dir, local_files_only=True, use_safetensors=True,
                                              attn_implementation="eager", output_loading_info=True)
    if loading.get("missing_keys") or loading.get("mismatched_keys"):
        raise ValueError(f"Uninitialized weights: {loading}")
    model.eval()
    if args.graph == "encoder":
        module = Encoder(model)
        args_torch = (torch.zeros(1, 3, 1024, 1024),)
        if args.fixed_position_grid:
            backbone = model.vision_encoder.backbone
            with torch.no_grad():
                hw = backbone.patch_embed(args_torch[0]).shape[1:3]
                backbone.register_buffer("fixed_grid", backbone._get_pos_embed(hw).detach())
            backbone._get_pos_embed = lambda hw: backbone.fixed_grid
        inputs = [ct.TensorType(name="image", shape=args_torch[0].shape)]
        outputs = ["feature0", "feature1", "embedding"]
    else:
        module = Decoder(model)
        names = ["feature0", "feature1", "embedding", "points", "labels"]
        count = args.fixed_points or 2
        shapes = [(1,32,256,256), (1,64,128,128), (1,256,64,64), (1,1,count,2), (1,1,count)]
        args_torch = tuple(torch.ones(s, dtype=torch.int32 if n == "labels" else torch.float32) for n,s in zip(names,shapes))
        npoints = args.fixed_points or ct.RangeDim(lower_bound=1, upper_bound=128, default=2)
        shapes[-2:] = [(1,1,npoints,2), (1,1,npoints)]
        inputs = [ct.TensorType(name=n, shape=s, dtype=np.int32 if n=="labels" else np.float32) for n,s in zip(names,shapes)]
        outputs = ["masks", "scores"]
    with torch.no_grad():
        traced = torch.jit.trace(module.eval(), args_torch, strict=False, check_trace=False)
    package = ct.convert(traced, convert_to="mlprogram", inputs=inputs,
                         outputs=[ct.TensorType(name=n, dtype=np.float32) for n in outputs],
                         minimum_deployment_target=ct.target.macOS15, compute_precision=ct.precision.FLOAT16,
                         skip_model_load=True)
    package.save(str(args.output))


if __name__ == "__main__":
    main()
