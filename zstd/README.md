# zstd 1.5.7, the decoder

The decoder of [Zstandard](https://github.com/facebook/zstd), from the release archive `zstd-1.5.7.tar.gz`
(SHA-256 `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3`): `lib/zstd.h`, `lib/zstd_errors.h`,
`lib/common/` and `lib/decompress/`, unchanged, less the files only the compressor and the thread pool need.
Copyright (c) Meta Platforms, Inc. and affiliates; BSD license, see `LICENSE`.

It unpacks the TAK packets that phones send (see `tak/README.md`). This folder is outside the library's
source filter on purpose: `source/graphics/TFT/KeyboardViewZstd.c` includes the sources, so the decoder is
compiled once, and only into builds that have the keyboard view.
