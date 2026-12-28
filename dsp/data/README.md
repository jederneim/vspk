# HRTFs and room responses from the SADIE II database

| File | Head | Content |
|---|---|---|
| `KU100.vhrtf` | Neumann KU100 (subject D1) | 314 directions, 256 samples |
| `KEMAR.vhrtf` | KEMAR (subject D2) | 314 directions, 256 samples |
| `KU100-room.vhrtf` | KU100 in a listening room | 8 directions, 14,400 samples |
| `KEMAR-room.vhrtf` | KEMAR in a listening room | 8 directions, 14,400 samples |

All at 48 kHz, in the internal format of docs/SPEC.md 5.9. License and reference: `LICENSES/SADIE-II.txt`
(Apache License 2.0). The samples are unchanged. Left out are:

- free field: all directions but the horizontal plane every 5 degrees, elevations of 15, 30, 45, 60 and 75
  degrees above and below every 15 degrees, and straight up and down
- room: all directions but the horizontal plane every 45 degrees, and the zeros with which the database fills
  up the responses

## Making them again

The source is version 2-2, <https://doi.org/10.5281/zenodo.12092466>: `D1_HRIR_SOFA.zip`, `D1_BRIR_SOFA.zip`,
`D2_HRIR_SOFA.zip` and `D2_BRIR_SOFA.zip`. From each, the file at 48 kHz:

| SOFA file | SHA-256 |
|---|---|
| `D1_48K_24bit_256tap_FIR_SOFA.sofa` | `9af7cb19531e52fb7ae8ec92621e6ab62b1d5fe584b3742be36699a0ddb0ccd4` |
| `D1_48K_24bit_0.3s_FIR_SOFA.sofa` | `f61cc7e0919bc40d95af84aea24e599c6b0a74256adf9f19350add060abd7c8b` |
| `D2_48K_24bit_256tap_FIR_SOFA.sofa` | `bb4f3d4126e686f438c4dcd8c11541e62393c0d90db1da6f17d1dd13d01c8ef7` |
| `D2_48K_24bit_0.3s_FIR_SOFA.sofa` | `3c0f31d70f616f13ae67dfad0eb5f59f7d9ba53f74e56d83835dfc3530607782` |

```sh
build/dsp/vspk-convert-sadie build/cli/vspk hrir D1_48K_24bit_256tap_FIR_SOFA.sofa KU100.vhrtf
build/dsp/vspk-convert-sadie build/cli/vspk brir D1_48K_24bit_0.3s_FIR_SOFA.sofa KU100-room.vhrtf
```

The same with D2 gives the KEMAR files. The result is the same to the byte.
