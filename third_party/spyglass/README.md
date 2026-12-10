# spyglass (ported subset)

Source: https://github.com/EndstoneMC/spyglass at tag `v0.4.0` (commit `abb571688c52a4acb0f2dfbd0b202a78146e4767`), MIT licensed (see `LICENSE`).

BedrockMCP builds the packet capture into its payload instead of injecting a spyglass DLL. Only the capture and the client reflection decoding are kept. The ImGui overlay (which opens as soon as the DLL loads, F12), its D3D11/D3D12 and input hooks, the mouse `feed` hook, the export dialog, the field byte-range recorder, the injector, the Android code and the libhat and funchook dependencies are not included.

Kept unchanged:

- `src/bedrock/` (client layout mirrors), except that `input/mouse.h` and `network/packet_serializers.h` are left out.
- `src/spyglass/allocator.cpp`, `detail.h`, `error.h`, `error.cpp`, `filename.h`, `filename.cpp`, `filename_table.inc`, `reflect.h` (declarations added).

Local changes:

- `hook.h`, `hook.cpp`: only the vtable swaps; `FunctionHook` and funchook are gone, Windows only.
- `signature.h`, `signature.cpp`: the Windows `createPacket` patterns of v0.4.0 are tried in order instead of one set chosen at build time, and `verify_client` is gone (each pattern must match exactly once in `.text`). A small IDA-style scanner replaces libhat. `client_version` and `client_name` read the executable's version resource and package.
- `network.h`, `network.cpp`: packets go to `capture.h` instead of the overlay's `View`; the `PacketSchemaReader` range recorder and the sub-chunk debugging switch are gone; a failed install throws instead of only reporting.
- `capture.h`, `capture.cpp`: replace `overlay/capture.*` and `View` with a small API for the payload (install, status, restart, pause, on-demand client fields). Statistics, filters, the selection and caches are gone.
- `store.h`, `store.cpp`: from `overlay/store.*`, write-only (readers open the files themselves), with the same on-disk format version 2 that `tools/packetlog` reads. Captures are named `bedrock_mcp_*.cap` and `.index` in `%TEMP%`; the separate `.fields` file is gone. The writer thread holds the file lock while it writes, so `restart` cannot close a file under it.
- `reflect.cpp`: a local base64 encoder replaces `overlay/bytes.h`. `decode_fields_guarded` and `decode_body_guarded` run the decoders behind a structured exception handler and turn reflection off after a fault, and `reflection_enabled` limits reflection to the client line the headers are compiled for (`MINECRAFT_VERSION_*` in the top-level `CMakeLists.txt`). Eager decoding of registry-dependent packets is off unless `packet_eager_fields` is set in `config.json`.
