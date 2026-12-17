# libchdr in acemd

The bundled source comes from the libchdr v0.3.0 import in rxpce.
It pins upstream commit `93d8c239ff0d4e8d7722985992649fce12d2463b`
and archive SHA-256 `59238fbd59428d2b540f41149de5dc0794d8d9050ebc1ae82d24096f3f60ab62`.
The retained library sources and build files are unchanged.

acemd links the static target with the bundled miniz 3.1.1, LZMA SDK 25.01,
Zstandard 1.5.7 and dr_flac 0.13.3. Block CRC verification is enabled.
The included notices select the BSD option for Zstandard and the
MIT No Attribution option for dr_flac.

[Upstream source](https://github.com/rtissera/libchdr/tree/93d8c239ff0d4e8d7722985992649fce12d2463b)
