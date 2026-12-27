"""Build-time only: export image graphs referencing Meta's unmodified safetensors.

End users download the official weights directly; neither Python nor a converter
is required in the editor. See docs/local-masks.md for pinned dependencies.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort
import torch
from onnx import numpy_helper
from transformers import Sam2Model

parser = argparse.ArgumentParser()
parser.add_argument("--model", default=".deps/sam2-base-plus")
parser.add_argument("--output", default="assets/sam2-base-plus")
args = parser.parse_args()
root, output = Path(args.model), Path(args.output)
output.mkdir(parents=True, exist_ok=True)
torch.set_num_threads(8)
torch.manual_seed(47)
model = Sam2Model.from_pretrained(root, local_files_only=True, attn_implementation="eager").eval()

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
        out = self.model(image_embeddings=[feature0, feature1, embedding],
                         input_points=points, input_labels=labels,
                         multimask_output=True)
        return out.pred_masks, out.iou_scores

image = torch.randn(1, 3, 1024, 1024)
encoder = Encoder(model)
decoder = Decoder(model)
with torch.inference_mode():
    features = encoder(image)
    prompts = (torch.tensor([[[[512., 512.], [120., 120.]]]]), torch.tensor([[[1, 0]]], dtype=torch.int64))
    predicted = decoder(*features, *prompts)
    torch.onnx.export(encoder, (image,), str(root / "encoder.full.onnx"),
        input_names=["image"], output_names=["feature0", "feature1", "embedding"],
        opset_version=17, do_constant_folding=False, dynamo=False)
    torch.onnx.export(decoder, (*features, *prompts), str(root / "decoder.full.onnx"),
        input_names=["feature0", "feature1", "embedding", "points", "labels"],
        output_names=["masks", "scores"], opset_version=17, do_constant_folding=False, dynamo=False,
        dynamic_axes={"points": {2: "num_points"}, "labels": {2: "num_points"}})

data = (root / "model.safetensors").read_bytes()
header_size = struct.unpack("<Q", data[:8])[0]
header = json.loads(data[8:8+header_size])
offset = 8 + header_size
lookup = {}
for name, info in header.items():
    if name == "__metadata__":
        continue
    first, last = info["data_offsets"]
    raw = data[offset+first:offset+last]
    lookup[(tuple(info["shape"]), hashlib.sha256(raw).digest())] = (offset+first, len(raw))

report = {}
for kind in ["encoder", "decoder"]:
    graph = onnx.load(str(root / (kind + ".full.onnx")))
    external_bytes, inline_bytes = 0, 0
    for tensor in graph.graph.initializer:
        raw = numpy_helper.to_array(tensor).tobytes()
        key = (tuple(tensor.dims), hashlib.sha256(raw).digest())
        if key in lookup:
            start, size = lookup[key]
            onnx.external_data_helper.set_external_data(tensor, "model.safetensors", offset=start, length=size)
            tensor.ClearField("raw_data")
            external_bytes += size
        else:
            inline_bytes += len(raw)
    # Save without re-materializing the external tensor data.
    path = output / (kind + ".onnx")
    path.write_bytes(graph.SerializeToString())
    # Resolve the same file by an absolute path for development validation only.
    for tensor in graph.graph.initializer:
        for item in tensor.external_data:
            if item.key == "location": item.value = str((root / "model.safetensors").resolve())
    options = ort.SessionOptions()
    options.intra_op_num_threads = 8
    verify_path = root / (kind + ".verify.onnx")
    verify_path.write_bytes(graph.SerializeToString())
    session = ort.InferenceSession(str(verify_path), options, providers=["CPUExecutionProvider"])
    values = [image] if kind == "encoder" else [*features, *prompts]
    actual = session.run(None, {name.name: value.numpy() for name, value in zip(session.get_inputs(), values)})
    expected = features if kind == "encoder" else predicted
    error = max(float(np.max(np.abs(a - b.numpy()))) for a, b in zip(actual, expected))
    assert error < .002, (kind, error)
    report[kind] = dict(graph_bytes=path.stat().st_size, external_bytes=external_bytes,
                        inline_bytes=inline_bytes, max_reference_error=error,
                        sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                        inputs=[dict(name=x.name, shape=x.shape, type=x.type) for x in session.get_inputs()],
                        outputs=[dict(name=x.name, shape=x.shape) for x in session.get_outputs()])
    print(kind, report[kind], flush=True)
report["weights_sha256"] = hashlib.sha256(data).hexdigest()
(output / "manifest.json").write_text(json.dumps(report, indent=2) + "\n")
