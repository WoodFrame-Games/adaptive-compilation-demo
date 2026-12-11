# Phone benchmark

Headless ARM64 build of the same 16 kernels from `generated\kernels_gen.cpp`, run directly on the phone through `adb shell`.

- Device: OnePlus CPH2083, Android 9, arm64-v8a, 8 cores, ~2.8 GB RAM.
- Built with `clang --target=aarch64-linux-gnu -static -nostdlib -nostdinc -ffreestanding`, no libc/libm: syscalls plus local math approximations (sin/cos/exp/sqrt/atan2).
- Pinned to one CPU core; internal buffer 160×90, same as the Windows demo.
- `kernels_phone.inc` is the current `kernels_gen.cpp` with Windows includes and `__declspec` stripped. The AVX2 mode is guarded by `#if defined(__x86_64__) || defined(_M_X64)` in the generated source, so on ARM64 MODE 2 falls back to the scalar loop and the same source cross-compiles.
- Status: `phone_bench` was rebuilt for ARM64 against the AVX2-generation source, but the device went `offline` in adb before the rerun, so the new p95 numbers are pending a USB reconnect. Previous baseline: p95 34.3–35.3 ms, ~29 FPS on the raymarch scene.
- `phone_bench` benchmarks all variants, picks the champion, then renders 240 raymarch frames and prints FPS/avg/p95/CPU.
- `phone_bench_fast` is the same program compiled with `-O3 -ffast-math` — the aggressive tier. On this phone it cut raymarch from 33.27 ms / 29 FPS to 28.08 ms / 34 FPS.
- `phone_runs.txt` contains five captured runs of the base tier.

Push and run:

```
adb push phone_bench /data/local/tmp/phone_bench
adb shell chmod +x /data/local/tmp/phone_bench
adb shell /data/local/tmp/phone_bench
```
