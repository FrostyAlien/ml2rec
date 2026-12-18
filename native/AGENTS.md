# Native (C++) instructions

This directory builds `libml2rec.so` for Android x86-64 (API 29). It contains:
- the VRS writer: vrslib, cross-compiled, which compresses records with lz4 and zstd;
- per-stream bounded queues and writer threads;
- the AMD hardware H.265 encoder via NDK `AMediaCodec` (libopus and libjpeg-turbo are planned, not built);
- native capture: Camera2 for the RGB camera, `ASensorManager` for the headset IMU, and the OpenXR streams through the handles C# hands over;
- the `extern "C"` shim that C# calls (`include/ml2rec/ml2rec.h`, described in `docs/api/c.md`).

## Rules
- C++17, which is what VRS requires. Use `<cstdint>` types only.
- The C ABI is small and stable. C++ exceptions never cross it: every exported function catches everything and returns a status code.
- Platform sensor callback threads (Camera2, `AImageReader`, AAudio) never allocate. They never block except for two mutex waits. Only Camera2's `onClosed` (`android/camera2_source.cpp`) and the degraded `WakeSignal::signal` fallback when `eventfd` is unavailable may wait for a mutex. Callbacks copy at most once into a preallocated slot (or run a single-pass CPU area resample on the Main reader's CPU fallback when `live_width`/`live_height` is unlisted in Main's stream table). Bounded exception for `camera2_fanout` and `camera2_hub`. When `rgb_cv` live frames run alongside `rgb_mr`, under `main_camera_owner == "app"`, or through a persistent `CameraHub`, `Camera2ReaderSource`'s `AImageReader` callback submits to `AMediaCodec` with non-blocking `AMediaCodec_dequeueInputBuffer(..., 0)` in a single pass over the gralloc image — either copying once into a cached `LiveFrameRing` slot before feeding the encoder (full-size live; measured p99 ~2.4 ms on ML2) or running fused `Nv12Resampler::copyToNv12AndResize` into both the encoder input buffer and a downscaled live slot (falling back to `resizeToNv12` alone if the encoder is busy or failed; `docs/measurements/v0.1.5-live-cv-downscaling.md`). If the ring is busy, the reader skips a live frame when it cannot reserve a slot or queues completion if it has already written the pixels. Elsewhere in capture and writing, keep allocation bounded and recycled.
- Each stream owns a bounded queue. When it is full, drop the frame and increment that stream's drop counter; track upstream gaps, timeouts and fallbacks separately rather than hiding them.
- `AMediaCodec`:
  - Match outputs to capture metadata by presentation time, never by order. It is the capture `t_ns`/1000 for caller-queued frames (`frames_from_caller`), and the Camera2 sensor timestamp `raw_capture_time_ns`/1000 for `camera2_surface` (set by the camera), `camera2_fanout` and `camera2_hub` (queued by the core so outputs match `Camera2Source::handleResult`).
  - Set `max-bframes` = 0.
  - Request a sync frame at start, after resume, and after any reconfiguration.
  - Confirm with `AMediaCodec_getName` that the codec is hardware before starting, and log the name.
  - Count encoder sessions against the registry's budget in the resolver, not hardcoded in native code; native enforces hardware codec limits and refuses what the hardware refuses.
- Platform batching requires verifiable draining at stop (Android API 29 NDK has no `ASensorEventQueue_flush`, so IMU HAL batching stays off unless drained via Java). Avoid fixed idle poll loops (required polls such as the 2 ms eye tracker are not idle loops), and share runtime pose lookups only on identical raw timestamps without altering OpenXR query times.
- Name every thread the core creates (including VRS's writer via `setInitCreatedThreadCallback`), and verify scheduling changes with traces before pinning threads or lowering priority on writers or housekeeping. From core threads using JNI, attach once, cache global references, detach on exit, and never hold global locks across IPC.
- Keep VRS writes buffered (propagating rollover and flush errors) and synced coarsely; disable VRS compression on already-compressed streams; use `CLOCK_MONOTONIC` for all waits and timeouts on Android API 29 (including ensuring VRS collection cannot stall on backward wall-clock steps).
- Stop capture promptly on permanent writer failure from a thread that does not join itself; a bounded Stop never abandons in-flight kernel I/O (destroy waits for the thread to finish), and backlogs are budgeted by held buffer bytes rather than payload alone.
- VRS records are stamped with capture time. The background writer's flush cutoff trails by about 2 s, so late frames stay in order.
- Tiling several cameras into one encoded image is allowed only when their capture times agree within the configured tolerance.
- **Compiler-friendly loops and SIMD (`docs/perf-reference.md`, §1.2 and §1.5).** Write bulk pixel, audio and array loops so LLVM (`-march=znver2`) can auto-vectorize them: hoist struct fields, bounds and strides into local scalars before inner loops, apply `__restrict__` only under a proven non-overlap contract (critical for `uint8_t*` / `std::byte*` aliasing), specialize unit/common strides as compile-time constants, and keep inner loops free of cold calls, unpredictable branches and loop-carried dependencies. Trust compiler auto-vectorization and `memcpy` for bandwidth-bound loops; reserve explicit SIMD for profiled compute-bound bottlenecks, and avoid Zen 2 microcoded traps (`_mm_dp_ps`, hand-written BMI2 `pdep`/`pext`, `vgather*`).
- **Zen 2 cache and code-size discipline (`docs/perf-reference.md`, §1.2 and §1.5).** Pack hot traversed structs densely and keep cold metadata out-of-line so scans stay within 32 KiB L1d / 512 KiB L2. Fuse bulk frame or array transforms into single-pass rows or L2-sized strips so multi-megabyte streams do not repeatedly sweep the 4 MiB shared L3, and keep cold error/logging helpers out of hot functions to preserve the 32 KiB L1i and Op-Cache. Never use non-temporal stores on buffers the CPU will read back soon.

## Threads and lifetimes
- **One owner per lifecycle.** A source's open, close, failure and reopen state belongs to one thread: the sampler, a pose thread or the stream's own thread. Other threads send it requests or events; they do not share its flags. The camera path (`VideoPipeline`, `CameraRig`) is the exception: Camera2 callback, open, close, drain and caller threads share its state, so change it only with tests that replay the event orders it has met (eviction during a reopen, a late `onClosed`, encoder failure during a stop).
- **No new lock-free protocols.** Code that must not block (platform callbacks) uses the tested pieces: `SpscQueue`, `FixedQueue`, `CallGate`, or a `try_lock` that skips or defers work. A decision that reads two atomics goes under one lock or onto the owning thread, not behind a fence or a re-check. Other atomics hold counters, or single flags read for reports. Keep exceptions limited to the XR snapshot, camera rechecks, the single-writer PTS boundaries in `CameraHub`, the two callback locks in Rules and the bounded recheck in `FrameMatcher::take`. The hub resets boundaries with all sink gates closed. The result callback publishes the first eligible PTS, the image callback tracks the last queued PTS, and detach publishes that upper bound after closing the image gate. Only while holding an encoded output, the drain rechecks for deferred metadata every 4 ms until the original deadline.
- **Threads are owned.** Every `std::thread` has one owner that joins it; never `detach()`. A thread captures `this` only when its owner joins it before members are destroyed. Work that outlives a bounded stop (a camera still closing) holds only its own heap state.
- **Callback contexts live until the last callback.** A context handed to Camera2 or `AImageReader` is heap-owned and freed only after that object's last callback; its `CallGate` closes before anything it reaches is destroyed. `shared_ptr` is for such objects and for `CameraHub`, shared by the live camera handle and an attached recording through drain. The process registry holds a weak reference. Everything else has one owner. Last callbacks, as the headset showed:

  | Object | Last callback | Trap |
  |---|---|---|
  | `ACameraCaptureSession` | `onClosed` | It can come late: keep the context until it does. About 7 frames are in flight at stop, so capture results stay open until `ACameraDevice_close` returns |
  | `ACameraDevice` | `ACameraDevice_close` returning (it is synchronous) | Capture callbacks can still come after `onError` |
  | `AImageReader` | `AImageReader_delete` returning | On Android 10 it deadlocks with a callback already posted: check the reader gate before `AImageReader_acquireNextImage`, and delete outside close locks |
  | Encoder input surface | the camera's close | The camera may still write after the encoder goes: the rig holds the `ANativeWindow` until the camera has closed |

- **Clang thread safety.** Use `src/thread_annotations.h`: `GUARDED_BY` on mutex-protected fields, `REQUIRES` for locks held by the caller, `ACQUIRED_BEFORE` for nested locks. Warnings are errors on host and Android. Escape hatches are rare and need a one-line reason.
- **Review questions for lifecycle code.** Can a stop, close, reopen or callback path throw and leave flags half set? Can a callback arrive after its gate closed but before its target is gone?

## Build
- Host test builds use libc++ DEBUG hardening. Android omits it because users build with the NDK their Unity ships.
- Host (quick tests only; never shipped):
  `cmake -G Ninja -S native -B native/build/host && ninja -C native/build/host && ctest --test-dir native/build/host --output-on-failure`.
  The test binaries are `native/build/host/ml2rec_tests` and `ml2rec_system_tests`; `ml2rec_write_synthetic` writes the synthetic recording the Python tests read.
- Host under ThreadSanitizer, with the debug checks (`NDEBUG` off). It covers no Android code (cameras, encoder):
  `cmake -G Ninja -S native -B native/build/tsan -DCMAKE_BUILD_TYPE=Debug -DML2REC_SANITIZE=thread && ninja -C native/build/tsan && ctest --test-dir native/build/tsan --output-on-failure`
- Host under AddressSanitizer and UndefinedBehaviorSanitizer:
  `cmake -G Ninja -S native -B native/build/asan -DCMAKE_BUILD_TYPE=Debug -DML2REC_SANITIZE=address,undefined && ninja -C native/build/asan && ctest --test-dir native/build/asan --output-on-failure`
- Android x86-64, with the NDK that Unity bundles (or r27c): `unity/build_native.sh` configures, builds, archives the unstripped library by build ID under `artifacts/symbols/`, and copies it, stripped, into the Unity package. By hand:
  `cmake -G Ninja -S native -B native/build/android -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=29 -DANDROID_STL=c++_static && ninja -C native/build/android`
- `XR_ML_eye_tracker.h` (Khronos Apache-2.0/MIT, spec v1) is vendored under `native/third_party/openxr/` for CI and SDK-less builds; if the Magic Leap C SDK is installed at `~/MagicLeap/mlsdk/v1.12.0` (or passed via `-DML2REC_MLSDK_DIR=<path>` / `ML2REC_MLSDK_DIR`), CMake prefers its header.
- Dependencies are fetched at pinned versions with SHA-256 hashes into `native/.deps-cache/`. A version bump is one `build` commit that changes the URL and the hash.

## Style
- Format with clang-format (`native/.clang-format`).
- Names say their units (`t_ns`, `exposure_s`).
- Follow the root comment policy. Every codec or SDK workaround gets a one-line *why*.
