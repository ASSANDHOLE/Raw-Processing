"""Build small Core ML installation recipes from the two verified conversions.

Usage: pack-coreml-sam.py model.safetensors directory-with-mlpackages assets/sam2-coreml
The app expands the recipes only after ModelStore verifies the official download.
"""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import sys
import zlib

import numpy as np


def digest(data):
    return hashlib.sha256(data).hexdigest()


def main():
    weights, packages, destination = map(Path, sys.argv[1:])
    original = weights.read_bytes()
    manifest = Path(__file__).resolve().parents[1] / "assets/sam2-base-plus/manifest.json"
    if digest(original) != json.loads(manifest.read_text())["weights_sha256"]:
        raise ValueError("Unexpected SAM weights")
    header_size, = struct.unpack_from("<Q", original)
    header = json.loads(original[8:8+header_size])
    tensors = {}
    for name, tensor in header.items():
        if name == "__metadata__" or tensor["dtype"] != "F32":
            continue
        begin, end = tensor["data_offsets"]
        begin += 8 + header_size
        data = np.frombuffer(original, "<f4", (end-tensor["data_offsets"][0])//4, begin).reshape(tensor["shape"])
        for half, array in ((False, data), (True, data.astype("<f2"))):
            for transpose in ([False, True] if data.ndim == 2 else [False]):
                payload = (array.T if transpose else array).tobytes()
                tensors[digest(payload)] = dict(source=begin, half=half, columns=data.shape[1] if transpose else 0)

    for name in ("encoder", "decoder"):
        package = packages / (name+".mlpackage")
        folder = destination / name
        folder.mkdir(parents=True, exist_ok=True)
        model = package / "Data/com.apple.CoreML"
        shutil.copyfile(model/"model.mlmodel", folder/"model.mlmodel")
        shutil.copyfile(package/"Manifest.json", folder/"Manifest.json")
        blob = (model/"weights/weight.bin").read_bytes()
        residual = bytearray()
        segments = []
        pos = 64
        cursor = 0
        while pos < len(blob):
            magic, _, length, offset = struct.unpack_from("<IIQQ", blob, pos)
            if magic != 0xdeadbeef or offset < pos+24 or offset+length > len(blob):
                raise ValueError(f"Unexpected Core ML blob layout at {pos}")
            match = tensors.get(digest(blob[offset:offset+length]))
            if match:
                residual.extend(blob[cursor:offset])
                segments.append(dict(target=offset, length=length, **match))
                cursor = offset+length
            pos = (offset+length+63)//64*64
        residual.extend(blob[cursor:])
        # QByteArray qCompress format. The residual contains headers, padding and folded constants.
        (folder/"constants.z").write_bytes(struct.pack(">I", len(residual))+zlib.compress(residual,9))
        (folder/"recipe.json").write_text(json.dumps(dict(size=len(blob),sha256=digest(blob),segments=segments),
                                                        separators=(",",":"))+"\n")
        print(name, len(segments), "external tensors,", (folder/'constants.z').stat().st_size, "bytes of packed constants")


if __name__ == "__main__":
    main()
