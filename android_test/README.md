# Phone benchmark

Headless ARM64 build of the same 16 kernels from `generated\kernels_gen.cpp`, run directly on the phone through `adb shell`.

- Device: OnePlus CPH2083, Android 9, arm64-v8a, 8 cores, ~2.8 GB RAM.
- Built with `clang --target=aarch64-linux-gnu -static -nostdlib -nostdinc -ffreestanding`, no libc/libm: syscalls plus local math approximations (sin/cos/exp/sqrt/atan2).
- Pinned to one CPU core; internal buffer 160×90, same as the Windows demo.
- `kernels_phone.inc` is `kernels_gen.cpp` with Windows includes and `__declspec` stripped.
- `phone_bench` benchmarks all variants, picks the champion, then renders 240 raymarch frames and prints FPS/avg/p95/CPU.
- `phone_bench_fast` is the same program compiled with `-O3 -ffast-math` — the aggressive tier. On this phone it cut raymarch from 33.27 ms / 29 FPS to 28.08 ms / 34 FPS.
- `phone_runs.txt` contains five captured runs of the base tier.

Push and run:

```
adb push phone_bench /data/local/tmp/phone_bench
adb shell chmod +x /data/local/tmp/phone_bench
adb shell /data/local/tmp/phone_bench
```
