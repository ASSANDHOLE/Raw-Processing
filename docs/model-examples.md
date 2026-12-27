# How the README examples were made

These [README comparisons](../README.md#raw-denoising) use Raw Processing 1.3.5 on Apple silicon. The models ran on the full photographs before cropping. Each row uses the same region and magnification across all columns.

## RAW denoising

The jigsaw puzzle is a [raw.pixls.us](https://raw.pixls.us/) sample from a Panasonic DC-GX850, archive 2242, `P1000287.RW2` ([CC0](https://creativecommons.org/publicdomain/zero/1.0/)).

- The camera recorded the photo at ISO 2000. No noise was added.
- The [first crop](images/puzzle-rcd.png) uses RCD. The [second](images/puzzle-rawnind.png) uses RawNIND at 70% with color strength linked and **Keep fine texture in cleaner areas** enabled.
- Both reconstructions use +1.25 EV and the same [SDR preview transform](../src/gui/sam_engine.cpp). The 246 × 164 px region starting at (1366, 2336) is enlarged 2× with nearest-neighbor sampling.

## Object selection

The [selection workflow](local-masks.md) used SAM 2.1 Base+ followed by the FP16 version of ViTMatte-B. Each example uses the highest-scoring SAM candidate. With **Fill small gaps** on, the editor closes enclosed holes up to 1,600 pixels in area before ViTMatte runs. The middle column shows this input mask and the last column shows the resulting opacity. Neither mask was painted or feathered by hand.

Click positions below are percentages of the full image width and height, measured from the upper left.

| Setting | Folded paper | Flyaway hair |
| --- | --- | --- |
| Photo | Nikon Z 6, [raw.pixls.us](https://raw.pixls.us/) archive 3581, `DSC_0751.NEF` ([CC0](https://creativecommons.org/publicdomain/zero/1.0/)) | [*Hair In Wind* by Petr Kratochvil](https://commons.wikimedia.org/wiki/File:Hair_In_Wind.jpg) ([CC0](https://creativecommons.org/publicdomain/zero/1.0/)) |
| Input | 6064 × 4040 px, AMaZE, +1.7 EV | 1280 × 853 px, RGB decoded from the original JPEG and passed directly to the selection models |
| Include | (34%, 54%), (27.4%, 48%), (41.5%, 52%) | (50.5%, 32%), (30.8%, 35.5%), (65%, 35%) |
| Exclude | (31.8%, 76%) | None |
| Search band | General · ±64 px | Hair · ±160 px |
| Crop in pixels | 1440 × 960 at (1114, 1220), reduced to 576 × 384 | 390 × 260 at (44, 147), original size |
