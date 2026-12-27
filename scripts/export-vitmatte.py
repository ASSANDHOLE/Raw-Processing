"""Export the fixed 1024px ViTMatte-B graph, referencing the original checkpoint in place."""
import argparse
import hashlib
from pathlib import Path
import struct
import zipfile

import onnx
import torch
from transformers import VitMatteConfig, VitMatteForImageMatting
from transformers.models.vitdet import modeling_vitdet

parser = argparse.ArgumentParser()
parser.add_argument("checkpoint", type=Path)
parser.add_argument("config", type=Path)
parser.add_argument("output", type=Path)
args = parser.parse_args()
torch.set_num_threads(8)
torch.set_grad_enabled(False)
digest = hashlib.sha256
data = args.checkpoint.read_bytes()
if digest(data).hexdigest() != "b2521bcc4b719fb24611c39605b6642162fd7502e69b3cc846506ca921757b41":
    raise ValueError("Expected hustvl/vitmatte-base-composition-1k at bf486d01a7d9e3dbcc8400f7942835caf0eaf76e")

class Alpha(torch.nn.Module):
    def __init__(self):
        super().__init__()
        self.net = VitMatteForImageMatting(VitMatteConfig.from_pretrained(args.config, local_files_only=True))
        self.net.load_state_dict(torch.load(args.checkpoint, map_location="cpu", weights_only=True))

    def forward(self, tile):
        return self.net(pixel_values=tile).alphas

def relative_scores(attn, queries, rel_pos_h, rel_pos_w, q_size, k_size):
    height, width = map(int, q_size)
    depth = int(queries.shape[-1])
    grid = queries.reshape(-1, height, width, depth)
    relative_h = modeling_vitdet.get_rel_pos.__wrapped__(height, height, rel_pos_h)
    relative_w = modeling_vitdet.get_rel_pos.__wrapped__(width, width, rel_pos_w)
    rows = grid @ relative_h.transpose(1, 2)
    cols = (grid.transpose(1, 2) @ relative_w.transpose(1, 2)).transpose(1, 2)
    dots = attn.reshape(-1, height, width, height, width)
    return (dots + rows.unsqueeze(-1) + cols.unsqueeze(-2)).reshape(-1, height*width, height*width)

model = Alpha().eval()
sample = torch.zeros(1, 4, 1024, 1024)
sample[:, 3, :, :482] = 1
sample[:, 3, :, 482:542] = .5
modeling_vitdet.add_decomposed_relative_positions = relative_scores
args.output.parent.mkdir(exist_ok=True, parents=True)
torch.onnx.export(model, (sample,), str(args.output), input_names=["tile"], output_names=["alpha"],
                  opset_version=17, dynamo=False, do_constant_folding=False)
graph = onnx.load(str(args.output))
onnx.checker.check_model(graph)
lookup = {}
with zipfile.ZipFile(args.checkpoint) as archive:
    for info in archive.infolist():
        if info.compress_type != zipfile.ZIP_STORED:
            continue
        offset = info.header_offset
        name_len, extra_len = struct.unpack_from("<HH", data, offset+26)
        start = offset+30+name_len+extra_len
        lookup[digest(data[start:start+info.file_size]).digest()] = start
external = 0
for tensor in graph.graph.initializer:
    raw = tensor.raw_data
    start = lookup.get(digest(raw).digest())
    if start is None:
        continue
    onnx.external_data_helper.set_external_data(tensor, "pytorch_model.bin", offset=start, length=len(raw))
    tensor.ClearField("raw_data")
    external += len(raw)
if external < 380_000_000:
    raise ValueError("Unexpected model layout")
args.output.write_bytes(graph.SerializeToString())
print(f"External weights: {external} bytes; graph: {args.output.stat().st_size} bytes")
