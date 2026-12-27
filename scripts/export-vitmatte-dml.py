"""Create the DirectML ViTMatte graph from the pinned Core ML FP16 export (ONNX 1.19.1).

Run from any directory. The graph has no checkpoint data. Both graphs share
the same external FP16 weights and keep the tile and alpha interfaces in FP32.
"""
import hashlib
from pathlib import Path

import onnx
from onnx import TensorProto, helper


def convert():
    folder = Path(__file__).resolve().parents[1] / "assets" / "vitmatte-base"
    source = folder / "alpha-fp16.onnx"
    assert hashlib.sha256(source.read_bytes()).hexdigest() == "78713893d2ce0bb12bed14b5f58bdd041120374e26a7caa7d3f1263269a43237"
    model = onnx.load(source, load_external_data=False)
    nodes = []
    for node in model.graph.node:
        if node.op_type != "Resize" or node.name != "/net/backbone/embeddings/Resize":
            nodes.append(node)
            continue
        # DirectML needs FP32 for cubic interpolation of the fixed position table.
        # The four other Resize nodes stay in half precision.
        x, y = node.input[0], node.output[0]
        node.input[0], node.output[0] = x + "_float_for_resize", y + "_float"
        nodes.extend([
            helper.make_node("Cast", [x], [node.input[0]], name=node.name + "_to_float", to=TensorProto.FLOAT),
            node,
            helper.make_node("Cast", [node.output[0]], [y], name=node.name + "_to_half", to=TensorProto.FLOAT16),
        ])
    assert len(nodes) == len(model.graph.node) + 2
    del model.graph.node[:]
    model.graph.node.extend(nodes)
    data = model.SerializeToString()
    assert hashlib.sha256(data).hexdigest() == "59ab9c160fc6ed8810eb6ffc7af501af1f53cd7b658bec61f2424104562e8212"
    (folder / "alpha-fp16-dml.onnx").write_bytes(data)


if __name__ == "__main__":
    convert()
