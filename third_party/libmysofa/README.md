# libmysofa 1.3.5

Reads SOFA files (AES69, on top of HDF5). <https://github.com/hoene/libmysofa>, tag `v1.3.5`, commit
`6cc5b15a73e9bd97810d03767082edda7f315881`.

`src/hdf`, `src/hrtf` and `src/resampler` are the release's files, unchanged; its build files, tests and SOFA
files are left out. `CMakeLists.txt` and `config/` are ours.

Only the reader is compiled: not the k-d tree, the resampler and the rest of the interpolation, which Virtual
Speakers does itself. Nothing but the process `vspk import-hrtf` may call the library (docs/SPEC.md 5.9).

Licenses, all in `LICENSES/libmysofa.txt`: BSD 3-clause for the library, for the k-d tree by John Tsiombikas and
for the resampler of Speex (Jean-Marc Valin, Thorvald Natvig; two of its headers with the variant of the
Xiph.Org Foundation). `src/hrtf/portable_endian.h` is in the public domain.

To update: replace the three directories with those of the new release, read its changes, check the licenses, and
run the tests of `dsp/` (docs/TESTING.md), also with the SOFA files named there.
