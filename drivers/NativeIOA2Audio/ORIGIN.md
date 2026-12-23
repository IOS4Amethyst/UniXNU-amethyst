# NativeIOA2Audio (vendored)

Source: https://github.com/breezeczz/NativeIOA2Audio at b96ef3d69b65cd8a63dbb682481dc4711539c235 (the revision UniXNU's
`components.toml` pins), BSD-2-Clause-Patent (LICENSE). Local changes: `speaker_protection` publishes the Speaker's
'spac' property, and the shared state records the last control write and the last four Speaker volumes.

The ABI in `abi/ios27-24A446/IOAudio2Bindings.S` is the iPad fileset's. The amethyst kernel build does not assemble it: it passes it to
`scripts/gen-ioa2-bindings-d94.py`, which writes the same 46 thunks with the iPhone17,2 (D94) kernelcache's addresses
(`scripts/build-gop-legacy-display-27.py`).
