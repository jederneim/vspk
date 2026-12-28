# HRTF from the SADIE II database

`KU100.vhrtf`: the dummy head Neumann KU100 (subject D1), 314 directions, 256 samples at 48 kHz, in the
internal format of docs/SPEC.md 5.9. License and reference: `LICENSES/SADIE-II.txt` (Apache License 2.0). The
samples are unchanged. Left out are all directions but the horizontal plane every 5 degrees, elevations of 15,
30, 45, 60 and 75 degrees above and below every 15 degrees, and straight up and down.

## Making it again

The source is version 2-2, <https://doi.org/10.5281/zenodo.12092466>, `D1_HRIR_SOFA.zip`. From it, the file at
48 kHz, `D1_48K_24bit_256tap_FIR_SOFA.sofa`, with the SHA-256
`9af7cb19531e52fb7ae8ec92621e6ab62b1d5fe584b3742be36699a0ddb0ccd4`:

```sh
build/dsp/vspk-convert-sadie build/cli/vspk D1_48K_24bit_256tap_FIR_SOFA.sofa KU100.vhrtf
```

The result is the same to the byte.
