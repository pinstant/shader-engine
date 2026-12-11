# SDK app rc15 rebuild evidence

All 15 packages in the previous SDK app/sample wave were rebuilt on Windows against current SDK rc15 from source commit `8995983` (base `2420f98`). An optional experimental worker sample is staged separately in the same matrix. All 16 pass actual native build/package/pin-check and independent archive/manifest/file/ELF checks. None was published, installed or run on the Pi.

Every package declares `sdk_min=1.0.0-rc15`, and every ELF note requires 1224 ABI-table bytes with SDK 1.0.0-rc15. All manifests carry `sdk_built=1.0.0-rc15+206.8995983`. Source apps/code/assets are retained from the existing finish-apps wave; every non-ELF/non-manifest payload, including all shared licence files, is byte-identical to its previous archived package. Existing rc12 checkpoint archives remain unchanged.

Snake is now version 2 / 1.0.1 to avoid the immutable public version1 conflict. All other wave versions are retained (2048 stays 2 / 1.0.1). Fresh anonymous public HTTPS reads still show Snake 1 and 2048-1; other IDs are not visible, and Snake 2 manifest returns 404. This does not reserve hidden/pending versions: an authenticated reservation check still belongs to the later approved publication step. No credentials were read.

Validation: Windows static native pin d1c40f1 (SHA256 668ac23eed2d58bd1b5e192435707d05083e82562f4648f8a7dd728a631119ca) built C, C++ and Rust targets with installed LLVM15/Rust. Rust Cargo used offline mode. Per-subprocess PINSTANT_SDK and safe.directory were set for the isolated checkout; no PATH/global Git/launcher configuration changed. All 120 manifest-listed files, including 23 licence/notice files across 16 packages, pass exact size/SHA256. Raw manifest and ELF hashes are in artifact-matrix.csv/matrix.json; every individual file is in file-hashes.csv. Archives were reread and rehashed after NAS copy.

Host checks: Calculator 12+30=42, Timer running 1.0 second, BG Bench panel; Snake 180 frames with real Enter HID 0x28 and active board; 2048: 180 frames, bot 20 moves, best tile 32. Rendered screenshots inspected. Calculator/Timer unit tests and the optional worker sample's six API-mock modes pass under WSL ASan/UBSan; 2048 PCM exact-remainder unit test passes on Windows. The Calculator GCC host check disables its existing format-truncation warning; no app source was changed. Host rendering does not validate Pi GPU, real mixer/audio or physical input. Worker sample mock does not prove ARM concurrency; its extension remains opt-in and may report unavailable.

Artifacts: `//store.local/Projects/pinstant-handover-keep/rebuilt-sdk-apps-rc15-20261206/`. Full matrix, raw-manifest/ELF hashes, licence hashes, public feed snapshots, build/host logs and reproduction scripts accompany them. Only metadata sdk_min and Snake version/name changed in this source commit. No live launcher switch or publication.

| Target | Version | Bytes | Archive SHA256 |
|---|---:|---:|---|
| `samples/hello` | 1 | 48136 | `a2f6f9bb4d5790ce940d7649e5722e293c2f56c8e71f0d2f4eb8e83ce7d9bf88` |
| `samples/hello-cpp` | 1 | 48039 | `7847c24a1ed57adec0c223a985631d3d09f19a662c79b96edb27edef590e8177` |
| `samples/hello-rust` | 1 | 93431 | `bd2ef9cb40656b460e24c1818da338fd65b650a1019e02477553d432fb4c25c0` |
| `samples/https_get` | 1 | 301281 | `be3f34ec2037129762e85affbc6cff1d04dad13a948934d5d7a820b54b750a15` |
| `samples/lifecycle` | 1 | 48218 | `5276d21679781dadfcefdbe28926bb22fb1b0454c4979f06ed3f9cec731e205c` |
| `samples/planes` | 1 | 49048 | `d56f5a5bfa2f7e83953331a5ef65c48a4d7c069ff678769cab7f9634245c146c` |
| `samples/saves` | 1 | 50078 | `41fa797e2448b3a3bee6403834911916c0fa68af71327bc531cee1395d5058d4` |
| `samples/shell` | 1 | 97471 | `e365a82f256ac8891d421089ab84fd76cda782f306a66d87c79836249219e46b` |
| `samples/triangle` | 1 | 64923 | `378ab3c0e1ed2403d4bb32a058ffcbeba9ca0134a7eca5fa491d883f55a39795` |
| `samples/triangle-rust` | 1 | 91381 | `ad148522eb3e54b203a3e7b4df76735a92c5060bcd689963c1ba90142e5e495f` |
| `apps/micro/bgbench` | 1 | 111267 | `15269744ea4fff0838dada3b659c8414ae165929868c9cd932d759a983e79143` |
| `apps/micro/timer` | 1 | 209698 | `3543fbd9c85d752b854639f9e2e30ed747255b3271181fb88a9ca59c075c8aaf` |
| `apps/modal/calculator` | 1 | 287281 | `27a7083a6ae8c17d0a72a5c00ab9864e7d16576a4f1a39a12cc5d2743b265b1d` |
| `games/snake` | 2 | 392235 | `e72472a916d77e835f0214302677eedeeaf6b97a27c62e314d2bb924f823af23` |
| `games/2048` | 2 | 799902 | `b5b00521c195aed2d44b974beda0b834441318d861b212c2fd6f8511d6f58290` |
| `samples/workers` (optional) | 1 | 67339 | `dc4308f77aa2c033a007e37d3140f8d2139febb7a2682cf2621404b9dfbc9df9` |
