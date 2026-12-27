# RawNIND Bayer on macOS

The **RAW denoising** adjustment uses the bundled RawNIND Bayer model. It opens at 70% strength, with separate color control. Turning the row off restores the selected conventional demosaicer. The **Portrait reference (patch-based)** preset in the separate **Noise reduction** row uses the shared patch filter.

The Darwin engine compiles an FP32 MPSGraph on the selected Metal device. A tile takes RGGB planes shaped `1 × 4 × 512 × 512` and returns linear camera RGB shaped `1 × 3 × 1024 × 1024`. Reduced-precision fast math is disabled on supported systems. The graph reads the original weights from `models/rawnind-bayer-v1/model_bayer.onnx` after SHA-256 verification. Both the CLI test directory and app bundle include the model, license, and attribution. The packaged app has no Python dependency.

The shared pipeline handles tiled reconstruction, optional texture restoration, the glasses-rim correction, strength mixing, and export. The Metal patch filter uses the Windows compute kernels, with its noise estimate taken from the entire source image before tiling.

The shipped model hash is `5111f19a66a9377002e2ff4ca87de8e3303085b33e6dc11746e42ce811bf6cc1`. To reproduce the graph topology from the pinned ONNX with Python and the onnx package, run:

```sh
python3 scripts/generate-rawnind-graph.py assets/rawnind-bayer-v1/model_bayer.onnx src/platform/macos/rawnind_graph.inc
```

[Original model and license](https://github.com/trougnouf/rawnind_jddc#pre-trained-models) · [Pinned ONNX export](https://huggingface.co/pch/rawmakase-models/tree/ce76dbf/rawnind-utnet2-bayer)
