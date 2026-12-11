# SDK app rebuild evidence — 2026-12-06

All 15 targets below build and package with SDK 1.0.0-rc12 from source commit `5e5f8d7` (on top of `f564161`, base `8f052ff`). Each passed `pin check` for AArch64 static PIE. None was published or deployed.

Code fixes: 2048 now opens a handle stream on rc11+, keeps its 16-byte-aligned ring alive and preserves unwritten PCM across short/zero writes; the older push API remains a fallback. Its package is prepared as version 2 / 1.0.1. Snake already used rc11 sounds/music; its native harness needed an explicit unavailable-audio shim. The modal/micro native host needed `pin_boot_info`; BG Bench explanatory text was shortened after a rendered tour showed clipping.

Validation: `rustc --test games/2048/src/pcm.rs -o pcm-test.exe` passes the exact-remainder regression. Calculator computes 12+30=42, Timer shows a running one-second stopwatch, and BG Bench opens on the microapp host. Snake runs 180 frames including a scripted Enter/start; 2048 runs 180 frames with the bot making 20 moves and reaching tile 32. Screenshots were rendered and inspected. These host harnesses do not exercise the real OS audio mixer or GPU.

Reproduction: run `python tools/pin.py package <target>` for each table row. Native app hosts use `apps/modal/host/build_host.sh`; Snake uses `games/snake/host/build_host.sh`; 2048 uses `cargo build --release --manifest-path games/2048/host/Cargo.toml`.

Packages and a machine-readable matrix are preserved at `//store.local/Projects/pinstant-handover-keep/rebuilt-sdk-apps-20261206/`. Detailed build logs and host tours are in `~/pinstant-coordination/sdk-rebuild/`.

Unchanged targets retain their source manifest versions. Before publishing a rebuild of an existing immutable store version, prepare the appropriate next version and obtain the publication approval required by the handover. Actual console behavior and 2048 handle-audio playback remain untested here; root coordinates hardware validation.

| Target | Package | Bytes | SHA256 |
|---|---|---:|---|
| `samples\hello` | `com.pinstant.sample.hello-1.tar.zst` | 47375 | `cbc8b8ac6711550615da24ce4b36a80ac188e0b2372d34f88d6518b10192c607` |
| `samples\hello-cpp` | `com.pinstant.sample.hello-cpp-1.tar.zst` | 47417 | `1d953ca4e8afca9eb647fdda4161970817db91e0812aa3bb2e972d8322477733` |
| `samples\hello-rust` | `com.pinstant.sample.hello-rust-1.tar.zst` | 92499 | `98e8bf601a8eccd475fce5fe4a21d26a3d81585349280b10312f9da725af4eaa` |
| `samples\https_get` | `com.pinstant.sample.httpsget-1.tar.zst` | 300563 | `6baf4bc1de3440ba7fc94bb3b84d30dd6e908a7abcf6312dc66e2d7d93b4647e` |
| `samples\lifecycle` | `com.pinstant.sample.lifecycle-1.tar.zst` | 47483 | `fe6cf8147de65c75d15cac6c1046ee113f2fe82ca1c72f4a1a0390544a198fb9` |
| `samples\planes` | `com.pinstant.sample.planes-1.tar.zst` | 48309 | `0178f0dd3599483c1a779dd1f84ad06fdeb456e4a41e89e3cc33f494271238a2` |
| `samples\saves` | `com.pinstant.sample.saves-1.tar.zst` | 49352 | `6824ac594d57abfb0632c60e4acbfc293496bca891666a67d1a59849b42e0900` |
| `samples\shell` | `com.pinstant.sample.shell-1.tar.zst` | 96758 | `bb49f339e92d496972d2deb94df033537d61e189028b1e448c8a47287acc63cf` |
| `samples\triangle` | `com.pinstant.sample.triangle-1.tar.zst` | 64179 | `3fb7243e35163cf57e788fce009f4bb38a51770921350eeeb34778e5f1934aa5` |
| `samples\triangle-rust` | `com.pinstant.sample.triangle-rust-1.tar.zst` | 90986 | `45714c6d7b8d1c08da870e967a863963508e8be4f38cb700f77b8f7d0f50f564` |
| `apps/micro/bgbench` | `org.pinstant.micro.bgbench-1.tar.zst` | 111274 | `be040241e4ea51f1dac95494aef138a65be8808e4e0add401c5cccce23f928db` |
| `apps/micro/timer` | `org.pinstant.micro.timer-1.tar.zst` | 209682 | `85f22db41ef45caa2566fd516660e615f06a0ebbe2b279d75542765961a2817f` |
| `apps/modal/calculator` | `org.pinstant.app.calculator-1.tar.zst` | 287296 | `6d146f4b616fb102f7ad2d499f8dcd663fc7edd48a4e262440809bac23698a19` |
| `games/snake` | `org.pinstant.snake-1.tar.zst` | 391618 | `53efee77c5c0a575fe592339030b5ab440aad8865500704b6329ab238405f89c` |
| `games/2048` | `org.pinstant.2048-2.tar.zst` | 799096 | `e0817e21e878b8319e011a96a44e015c0b006216282f5bdfb4047a40df922fe6` |
