# C++17 & Android x86-64 Performance Optimization Guidelines & Audit Reference

> The [performance checklist](perf-checklist.md) defines the audit. Use this reference on
> demand to investigate a specific cost. Instruction timings, container sizes, code patterns
> and compiler options are examples tied to a build or workload. Verify them on the selected
> toolchain before using them to justify a change.
>
> **Target profile** — Real-time C++17 shared libraries (`libml2rec.so`) on **Android 10 (API 29) & API 30+, `x86_64`**, NDK Clang/LLD (`c++_static` / LLVM `libc++`), **4-core AMD Zen 2 mobile/XR SoC** sharing CPU, 4 MiB L3, memory bandwidth, and thermal budget with Unity 60 Hz rendering and ML perception.

---

## 1. CPU Microarchitecture, AMD Zen 2 & Android NDK x86-64 Compiler Flags

### 1.1 Android x86-64 and the ML2 target

Check the CPU features in the actual Android compile commands. The ML2 build targets
`-march=znver2` for both the core and its compiled dependencies. A generic x86-64 build
may emit different code or miss Zen 2 scheduling rules (for example, avoiding microcoded
`pdep`/`pext`). On NDK Clang, `-march=znver2` already enables AVX2, FMA, BMI2 and CLZERO
and defaults to 256-bit preferred vector width — separate `-mprefer-vector-width=256` and
`-mfma` flags are redundant. Enabling an instruction set does not guarantee vectorization,
and wide instructions in a bundled library tell us little about our hot paths.

- **Optimization level (`-O2` vs. `-O3`) and PGO**: Android NDK `Release` toolchains pass
  `-O3` by default, while LLVM already enables both loop and SLP vectorization at `-O2`.
  Because Zen 2 has a 32 KiB L1i and ~2,500-μop effective Op-Cache, `-O3`'s higher inline and
  unroll thresholds can inflate `.text` without speeding up bandwidth-bound code. Treat `-O2`
  as a strong baseline for control/cold translation units or when L1i/Op-Cache pressure appears,
  and reserve `-O3` (or Sample PGO via `-fprofile-sample-use` when device PMU counters show low
  Op-Cache share) for profiled hot compute translation units.
- **Floating-point contraction and symbol visibility**: Keep `-ffp-contract=off` on core code so
  pose and quaternion rounding stays deterministic (never `-ffast-math`). If an isolated compute
  or DSP library does not participate in pose math, scope contraction flags per target rather
  than weakening core precision. Compiling with `-fvisibility=hidden` and
  `-fvisibility-inlines-hidden` already marks internal symbols `dso_local` (covering the main
  optimization of `-fno-semantic-interposition`).
- **Server/HPC Zen 2 options that do not apply to ML2**: ML2 is a single-CCX 4-core UMA APU —
  multi-CCX/NUMA placement (`numactl`/`mbind`) does not apply. Do **not** enable
  `MADV_HUGEPAGE`/THP on Android (2 MiB pages inflate anonymous RSS and `lmkd` risk; fixed
  preallocated pools already eliminate steady-state page faults). Avoid unsupported or non-x86
  flags copied from server guides (`-falign-loops=32` is ignored on NDK r23b Clang 12; `-mllvm`
  options such as `-prefetch-distance`, `-enable-loopinterchange` and `-enable-npm` are invalid
  or non-x86).

Keep the supported hardware, floating-point behavior and ABI fixed in a source comparison.

### 1.2 AMD Zen 2 Mobile/XR APU Microarchitecture Specs (AMD Pub. #56305, Agner Fog, `uops.info`)
- **L1i**: **32 KiB** (8-way, 64 B line) — halved from Zen 1's 64 KiB to double Op-Cache. Code bloat (excessive inlining, template duplication, aggressive `-O3` unrolling, cold error paths in hot functions) hurts disproportionately.
- **Op-Cache (μop cache)**: 4,096 μops theoretical, **~2,500 μops effective single-thread**. Modal IC↔OC switching stalls front-end when hot loops overflow Op-Cache.
- **L1d**: **32 KiB** (8-way, 64 B line, 4–5 cyc int load-to-use, 7–8 cyc FP/vec). **L2**: **512 KiB** private unified per core (~12 cyc).
- **L3 Shared Victim Cache**: Desktop/server Zen 2 CCXs have 16 MiB, **but 4-core/8-thread mobile/XR APUs (Van Gogh/Mero lineage) have only 4 MiB shared non-inclusive L3 across all 4 cores**. A 1080p NV12 frame is ~2.97 MiB (3.11 MB), 1080p RGBA is ~7.91 MiB (8.29 MB), and tiled multi-camera frames can exceed 4 MiB on their own. Because L3 is a victim cache of the 512 KiB L2, even a **single** multi-MiB streaming pass overflows L2 and spills frame lines into the 4 MiB L3, evicting the 60 Hz renderer and perception working sets; multi-pass processing compounds this linearly. Always fuse CPU pixel or bulk array operations into a single row- or strip-wise pass sized to private cache (L1d ≤ 16–24 KiB to leave headroom for stack and the SMT sibling; L2 ≤ 128–256 KiB), and avoid re-writing constant planes or padding every frame when buffers can be initialized once.
- **Non-temporal (streaming) stores (`_mm256_stream_si256` / `_mm256_stream_ps`)**: On Zen 2, NT stores are **~20–29% slower** than standard `memcpy` for cache-resident buffers and yield marginal (< 7%) single-core copy gains even on large arrays. **Never** use NT stores for buffers the CPU will read back soon (such as a shared CPU ring read by both an encoder and a subscriber) — bypassing cache forces L2/L3 misses and doubles DRAM traffic. Consider NT stores **only** for strictly write-only, CPU-unread DMA destinations approaching or exceeding 4 MiB (and not already mapped write-combining/uncached); enforce 32-byte alignment + `_mm_sfence()`, avoid simultaneous multi-plane/multi-stride NT streams (Zen 2 has few write-combining buffers, so WCB thrashing collapses throughput), and evaluate them by **sibling-core L3 misses and Unity frame-time tails**, not raw copy microbenchmarks alone.
- **AVX2, vectorization balance & Zen 2 ISA traps**:
  - Zen 2's 2× 256-bit load and 1× 256-bit store pipes are saturated by LLVM's interleaved auto-vectorization and Bionic's AVX2/ERMS `memcpy`. For **bandwidth-bound** loops, naive hand-written AVX2 intrinsics often run **slower** than compiler auto-vectorization; reserve explicit SIMD for profiled **compute-bound** kernels (e.g., DSP filters or IEEE floating-point reductions that LLVM cannot legally reorder). Measure device power and sustained throughput before claiming a benefit.
  - **Microcoded / slow Zen 2 instructions to avoid**: Never use SSE4.1 `_mm_dp_ps` (`DPPS`, ~15 cyc / 7 μops, ~2× slower than manual SSE2 multiply-add); never use hand-written BMI2 `PDEP`/`PEXT` (~18 cyc microcoded on Zen 2; `-march=znver2` prevents LLVM from emitting them); avoid `VGATHER*` and excessive cross-128-bit-lane shuffles in pixel/array loops in favor of contiguous loads and in-lane shuffles.
- **TLB**: L1 dTLB = 64 entries (**256 KiB** reach w/ 4 KiB pages); L2 dTLB = 2,048 entries (**8 MiB** reach w/ 4 KiB pages).

### 1.3 Inspect the product build

Start with `native/CMakeLists.txt` and `unity/build_native.sh`. Record the NDK revision,
Clang version, target, effective optimization and floating-point flags for the relevant
translation units and the final link. Inspect the commands as built, including overrides.

| Question | Evidence |
|---|---|
| Which code can be optimized together? | Check the archive inputs, visibility, compile and link LTO flags, and the final caller. ThinLTO may inline across files. An SDK function pointer can still lead to a runtime call. |
| What survived linking? | Check section garbage collection, identical code folding, exported symbols and call targets. Keep the export map, hidden visibility and archive symbol controls consistent with the C ABI. |
| Can we trust the profile? | Match the installed build ID to archived symbols. Verify unwinding and source attribution. Check whether a sample lands in a vendor library, a syscall, an inlined caller or a folded function. |
| Did semantics survive? | Preserve exception handling at the C boundary, RTTI where required, NaN sentinels and pose rounding. Treat reassociation, contraction and lifetime assumptions as correctness questions. |

### 1.4 Find work the recorder can avoid

- **Sampling.** Count SDK calls per delivered sample. Check for duplicate conversions and
  lookups with identical timestamps, clocks and spaces. Preserve each source's cadence.
- **Video.** Count full-frame reads and writes along the active path. The
  [observed ML2 layout](measurements/spike-2026-12-11-cv-mr-live-fanout.md) takes the
  interleaved path in `copyToNv12`, bypassing the general chroma loop. Use a bulk copy
  only when both layouts are contiguous. Preserve stride and plane bounds.
- **Queues.** Choose capacity from source rate, tolerable delay and held bytes. Verify
  behavior with a stalled consumer. Keep the arithmetic general when the configuration
  permits arbitrary intervals, such as publishing every third live frame.

Let LLVM handle local arithmetic, inlining and vectorization. If a measured hotspot remains,
inspect the executed path (§7.2). Preserve integer ranges, aliasing guarantees and floating-point
semantics when testing alternatives.

### 1.5 Writing LLVM Auto-Vectorization- and Cache-Friendly Code

Write hot bulk loops so LLVM can emit clean, interleaved Zen 2 vector code without manual
intrinsics, and organize data so scans stay inside private caches:

- **Unblock alias and bounds analysis.** Under C++ strict aliasing (TBAA), `uint8_t*`,
  `unsigned char*` and `std::byte*` may alias any object — including a descriptor struct that
  holds loop bounds or strides. Hoist struct fields (`width`, `height`, `row_stride`,
  `pixel_stride`, plane base pointers) into local scalar variables before entering the inner
  loop. Apply `__restrict__` to input/output pointers only when the caller contract guarantees
  non-overlap, preventing LLVM from emitting heavy runtime overlap checks or giving up with
  `cannot identify array bounds`.
- **Keep inner loops unit-stride, branch-free and call-free.** Specialize common unit
  (`stride == 1`) and fixed-interleave (`stride == 2`) fast paths using compile-time constants
  instead of multiplying by runtime strides inside the innermost loop. Keep inner loops free of
  function calls (including per-element `memcpy` or logging), loop-carried true dependencies
  and unpredictable branches; express clamps and masks with simple branchless min/max/ternary
  operations so LLVM lowers them to SIMD (`vminps`/`vmaxps`/`vpblendvb`).
- **Let LLVM pick unrolling and interleaving.** Prefer ordinary counted loops over heavy
  iterator or range adapters on hot paths. Do not hand-unroll large loops aggressively —
  over-unrolling overflows Zen 2's ~2,500-μop effective Op-Cache. Move cold error handling,
  validation and logging into out-of-line (`[[gnu::cold]]` / non-inlined) helpers so hot
  functions fit cleanly in the 32 KiB L1i.
- **Match data layout to 64 B lines and the 4 MiB L3.** Pack frequently traversed fields densely
  with cold metadata split out (avoid padded AoS arrays that waste cache lines). Traverse
  multi-megabyte outputs in monotonically increasing row order (or L2-sized strips ≤ 128–256 KiB;
  inner working sets ≤ 16–24 KiB for L1d) so hardware prefetchers lock on and TLB entries stay
  warm. Align hot structures or buffers to 64 B (or 32 B for AVX2) only where profiling shows
  split-line or false-sharing penalties; Zen 2 executes unaligned 256-bit loads within a single
  64 B cache line without extra latency.
- **Diagnose before rewriting.** On a measured hotspot, replay the Android compile command with
  `-Rpass=loop-vectorize -Rpass-missed=loop-vectorize -Rpass-analysis=loop-vectorize` (§7.2) to
  identify the exact blocker before considering intrinsics.

---

## 2. Memory Allocation, Android Bionic Internals & Data-Oriented Design

### 2.1 Android Bionic Allocators (API 29 vs. API 30+)
- **Android 10 (API 29 — ML2 OS 1.12.0): jemalloc 5 (`external/jemalloc_new`)**
  - Built with mobile PSS caps: **`-DANDROID_MAX_ARENAS=2`** (all app, Unity, perception, camera, audio, writer threads funnel into 2 arenas vs `4 * ncpus` on desktop) and **`-DANDROID_TCACHE_NSLOTS_SMALL_MAX=8`** (bursting > 8 small objects hits the shared arena mutex).
  - **`LARGE_MINCLASS = 16 KiB`**: allocations >= 16 KiB leave slab runs for extents; above `tcache_maxclass`, every alloc/free takes arena extent locks.
  - **`dirty_decay_ms = 1000`** (`M_DECAY_TIME = 1`): frees decay after 1 s into `madvise(MADV_DONTNEED)` / `munmap()`, triggering cross-core **TLB shootdown IPIs** and forcing minor page faults + kernel page-zeroing on reuse.
- **Android 11+ (API 30+): LLVM Scudo (`AndroidConfig`)**
  - Uses a **shared pool of 2–8 mutex-protected TSDs** (`TSDRegistrySharedT<A, 8U, 2U>`) instead of lock-free per-thread TLS.
  - **Primary cutoff = `65,552 B`** (`64 KiB + 16 B` header): payload > 64 KiB routes to Secondary (`mmap` + `PROT_NONE` guard pages).
  - **Secondary Cache cap = `2 MiB`** (`DefaultMaxEntriesCount = 32`, `DefaultMaxEntrySize = 2 MiB`): any allocation **> 2 MiB** (e.g., 1080p NV12 ≈ 2.97 MiB, RGBA ≈ 7.91 MiB, 4 MiB write buffer) **always** runs `mmap` + `mprotect` + `munmap` + full-core TLB shootdowns + hundreds/thousands of minor page faults!

### 2.2 Compiler-Verified `libc++` (`c++_static`, ABI v1, `x86_64-linux-android29`) Traps
Verified via `static_assert` against both NDK r23b (`23.1.7779620`, Clang 12.0.8, bundled with Unity `6000.0.37f1`) and NDK r29 (Clang 20):

| Facility | Verified Layout / Cutoff | Hidden Allocation / Latency Hazard | Zero-Alloc Alternative |
| :--- | :--- | :--- | :--- |
| **`std::string`** | `sizeof == 24 B`, SSO = **22 chars + `\0`** | Length `>= 23` heap-allocates; passing literals/`string_view` to `const std::string&` allocates temporary; copy ctor is non-`noexcept`. | `std::string_view` on warm APIs; dense integer/enum IDs on hot paths. |
| **`std::function`** | `sizeof == 48 B`, `alignof == 16`, `__buf_ == 32 B` (8 B vptr -> **24 B max capture**; **16 B** if `alignof == 16`) | Capture > 24 B **OR capturing ANY type lacking `is_nothrow_copy_constructible`** (e.g., `std::string`, `std::vector`) silently calls `operator new` even at 8 B! Moving SBO invokes virtual `__clone`. | `void (*fn)(void*, ...)` + `void* ctx`; template callable; non-owning `FunctionRef` (16 B); owned `InplaceFunction<Sig, N>` with `static_assert`. |
| **`std::deque` / `std::queue`** | Block size = `sizeof(T) < 256 ? 4096 / sizeof(T) : 16` | 1-element `std::queue<int>` allocates a **4 KiB** block + map; 1 KiB struct allocates **16 KiB**/chunk; dynamic block alloc/free in steady state. | Fixed-capacity ring with explicit overflow handling. |
| **`std::list` / `std::map` / `std::unordered_map`** | `list<int>` 24 B/node; `map<int,int>` 40 B/node; `unordered_map<u64,u64>` 32 B/node + bucket array | 1 `malloc`/`free` per element, pointer chasing, TLB thrash; **C++17 `unordered_map` lacks heterogeneous lookup** (P0919R3 is C++20) -> `find("lit")`/`find(sv)` constructs temporary `std::string`. | Direct `std::array` index, flat sorted/linear vector, or fixed/SwissTable open-addressed hash map. |
| **`std::vector`** | `2×` geometric growth | Missing `reserve()`; custom dtor or non-`noexcept` move ctor triggers `move_if_noexcept` **silent deep-copy**; `resize(n)` zero-fills multi-MB buffers before overwrite; `clear()` retains peak capacity forever. | Hoist to member + `reserve()` + capacity cap; `static_assert(is_nothrow_move_constructible_v<T>)`; pre-allocated uninitialized byte pool for frames. |
| **`std::shared_ptr`** | `sizeof == 16 B`, separate control block 32 B | 2 allocs without `make_shared`; `make_shared` + `weak_ptr` pins entire `sizeof(T)` allocation until all `weak_ptr`s die; atomic `LOCK XADD` refcount bouncing; last-ref drop calls `free()` on RT thread. | `BufferPool` + RAII `BufferLease` (slot index) or `unique_ptr` with stateless/pool functor deleter; pass `const T&`/`T*` to non-owners. |
| **`std::ostringstream` / `to_string` / `regex` / `throw`** | `ostringstream` locks global `std::locale`; `throw` calls `__cxa_allocate_exception` (`malloc` + global mutex) | Hidden heap allocs, lock contention, unbounded unwind latency. **NDK r23b (Clang 12.0.8) caveat**: `<charconv>` `std::to_chars` supports **integers only** (floats need NDK r25+/LLVM 14+; use stack `char[]` + `snprintf` for floats on r23b). | Return status enums on hot paths; stack `char[]` + `to_chars`/`snprintf` on cold paths; defer log formatting off hot threads. |

### 2.3 Memory layout and retained capacity

- Prepare and reuse callback slots before capture. Inspect first-use faults separately from
  steady-state allocation. Check whether initialization already touched the pages before adding
  another write pass. Measure startup cost and memory pressure too.
- Preserve public field order, units and offsets. Zero reserved fields and check ABI sizes.
  For private data, start from the fields each thread touches together: pack hot scanned fields
  densely and move cold configuration or diagnostic metadata out of hot arrays (§1.5). Reserve
  `alignas(64)` separation for measured cross-core false sharing rather than padding arrays
  indiscriminately.
- Account for pool slots by aligned stride, VRS active and cached buffer capacities, record and
  allocator overhead, leases, and codec buffers. Distinguish queued payload, intentionally held
  records and total retained memory. Compare high-water marks with process memory and faults.
  Exercise large keyframes followed by small ones, stalled writes and low-memory alerts.
- Verify that control and diagnostic records have a bounded policy even after data streams
  hit their limits. Preserve drop reporting and the final status through recovery.

---

## 3. Data structures, ownership, compression and logging

### 3.1 Choose by workload

Dense IDs can use direct indexing. For small tables, compare a contiguous scan with indexed
lookup at the actual hit rate and record size. For a FIFO, choose capacity from source rate,
allowed delay and held bytes. Verify bounded work on overflow and preserve order for PTS
matching. A fixed ring avoids growing storage. Use a power-of-two capacity only when it fits
the queue design or a measured cost justifies it. Test cursor wraparound separately.

### 3.2 Buffer ownership and serialization

Trace acquisition, publication, last use and recycling, including all failure paths. A pool
lease can make ownership explicit. Verify that no final release allocates, frees or waits
on a callback. Count full-frame reads and writes across all owners, including codec input.
For fixed wire structs verify standard layout, trivial copyability, sizes and offsets.
Use `std::memcpy` for byte transfer and initialize VRS layouts once per stream.

### 3.3 Compression and writer cost

Use `CompressionPreset::None` for already compressed H.265, Opus and JPEG. For telemetry,
measure writer CPU, allocated bytes, file growth and stalls with representative records.
Record size and batching affect how often compression runs. Check the pinned VRS version
before estimating the cost. In particular, inspect the lifetime of the compressor in
`RecordFileWriter::writeRecordsSingleThread` and which payloads it skips. Keep scratch
space bounded and reusable. Require a device profile before patching the dependency.

### 3.4 Logging

Keep formatting, allocation and I/O off callbacks. Check log levels before evaluating costly
arguments. Latch or rate-limit repeated failures while keeping exact counters. Inspect code
layout only if profiling identifies a problem in a frequent caller.

---

## 4. Concurrency, x86-64 TSO & Android API 29 Real-Time Threading

### 4.1 Atomic operations and ownership

Start with the C++ memory model. List every writer, including reset, error and teardown paths.
Identify which data a flag publishes and which reads depend on ordering. On x86-64 a relaxed
atomic increment can still require a locked instruction. A sequentially consistent store may
use a memory exchange. Inspect the linked function before estimating the cost.

A load followed by a store can lose concurrent increments. Consider it only for a proven
single-writer statistic with no publication role. Preserve the ordering of state transitions
and wakeup handshakes. Test lost wakes and stop races. Verify lock freedom for the actual
atomic types used by callbacks.

### 4.2 Queues, cache lines and locks

For SPSC, prove both directions of the handoff. The producer publishes completed data and
the consumer publishes that a slot can be reused. Check acquire and release on both paths.
If multiple producers can enter, establish a bounded claim protocol or separate queues.
Pause a producer mid-claim and a consumer mid-drain to expose dependencies on peer progress.

Cached indices and cache-line separation trade memory and complexity for fewer coherence
transfers. Compare at the observed producer and consumer rates. Check queue occupancy,
cross-core contention and tail latency before adding padding.

A shared reader lock can still contend. Trace the lock holder, wait time and work inside
the critical section. Keep global locks out of IPC. For worker-side SDK handles, verify
lifetime and serialization requirements before removing a lock. Keep callbacks independent
of worker progress.

### 4.3 Critical Android API 29 Blocking, Clock & Threading Rules
- **API 29 `std::condition_variable::wait_for` `CLOCK_REALTIME` bug**: Verified in LLVM `libc++` `<__config>` — `_LIBCPP_HAS_COND_CLOCKWAIT` is gated on `__ANDROID_API__ >= 30`. On API 29, `wait_for`/`wait_until` converts to `system_clock` and calls `pthread_cond_timedwait` (`CLOCK_REALTIME`), **freezing on backward NTP/wall-clock steps** (including inside third-party libs like VRS!).
  - **Fix**: Wrap `pthread_cond_t` initialized with `pthread_condattr_setclock(&attr, CLOCK_MONOTONIC)` (supported since API 21 -> Linux `FUTEX_WAIT_BITSET_PRIVATE` on `CLOCK_MONOTONIC`) and compute deadlines via `clock_gettime(CLOCK_MONOTONIC, &ts)`, OR use `eventfd` + `poll(2)`/`epoll_wait(2)`.
- **Bionic has no `FUTEX_REQUEUE` wait-morphing**: Verified in `bionic/libc/bionic/pthread_cond.cpp` (`__pthread_cond_pulse` calls `__futex_wake_ex` directly). Always **unlock before `notify_one()`** (when object destruction is synchronized after `join()`) to avoid hurry-up-and-wait futex collisions; always wait with `while (!pred())`; coalesce wakeups (notify only on empty->non-empty or sleeping consumer).
- **Thread naming (`ERANGE` trap)**: Linux `TASK_COMM_LEN == 16` (15 visible chars + `\0`). Bionic `pthread_setname_np` returns `ERANGE` and silently leaves threads unnamed if `strlen >= 16`. Enforce `static_assert(sizeof(name) <= 16)` on every thread (including VRS via `setInitCreatedThreadCallback`).
- **Required polls, idle time and CPU affinity.** Preserve the 2 ms eye poll. Use interruptible
  monotonic deadlines and measure wakeups when sources are disabled. Do **not** hard-pin
  recorder threads (`sched_setaffinity` / `pthread_setaffinity_np`) to fixed cores by default:
  on a 4-core/8-thread headset shared with Unity 60 Hz rendering, ML perception and dynamic
  thermal throttling, pinning prevents the OS scheduler from migrating threads off busy or
  throttled cores and increases cache/SMT contention. Verify the effect of any affinity, timer
  slack or priority change with Perfetto `sched_switch`, `cpu_frequency` and
  `thermal_temperature` traces before adopting it.

- **Clean bounded shutdown**: Never `detach()`; never block indefinitely in `AMediaCodec_dequeueOutputBuffer(..., -1)`; stop order = stop/fence producers -> signal EOS/stop -> wake monotonic waits -> `join()` all threads (never self-join from failing writer thread) -> close codec & flush/close VRS -> destroy sync objects.

---

## 5. Android NDK Pipelines, Flash Storage I/O & Unity/JNI Boundaries

### 5.1 Native Media, Camera & Sensor APIs (API 29 Specifics)
- **Camera2 -> `AMediaCodec`**: Zero-copy Surface (`AMediaCodec_createInputSurface`, `COLOR_FormatSurface`) preferred. When CPU access via `AImageReader` is required, note that NDK r23b/API 29 `AImageReader_new` is already equivalent to `AImageReader_newWithUsage(..., AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, ...)` (call `AImageReader_newWithUsage` only when custom usage flags are needed, and never omit `CPU_READ_OFTEN` when CPU reads are required or buffers may be uncached/WC and 10× slower); always inspect `rowStride`, `pixelStride`, and `plane_data_length` on all 3 planes of `YUV_420_888`, convert in a single pass, and `AImage_delete()` on every exit path. Check `ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE` before interpreting timestamps.
- **`AMediaCodec` API 29 gotchas**:
  - `AMEDIAFORMAT_KEY_MAX_B_FRAMES` and `AMEDIACODEC_BUFFER_FLAG_KEY_FRAME` were added to NDK headers in API 34; on API 29 pass literal `"max-bframes"` (`0`) and `constexpr uint32_t kKeyFrameFlag = 1u;`.
  - Verify hardware acceleration at startup via Java API 29 `MediaCodecInfo.isHardwareAccelerated()` / `!isSoftwareOnly()`, instantiate by vendor name, and assert `AMediaCodec_getName()` is neither `OMX.google.*` nor `c2.android.*`.
  - Use bounded waits on drain threads. A single callback input attempt with timeout zero may drop and count on busy. Never spin or wait indefinitely. Async mode (`AMediaCodec_setAsyncNotifyCallback`, API 28): never mix with `dequeue*`; **must re-call `AMediaCodec_start()` after `AMediaCodec_flush()`**; never call `stop()`/`delete()` or acquire teardown locks inside callbacks (ABBA deadlock).
  - Separate `AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG` (VPS/SPS/PPS) and match output buffers to capture metadata strictly by `presentationTimeUs`.
- **`ASensorManager` & `AAudio`**: Use `ALooper_pollOnce` + `while (ASensorEventQueue_getEvents(q, buf, capacity) > 0)` batch drain (note API 29 NDK lacks `ASensorEventQueue_flush`). In AAudio callbacks: zero alloc/lock/I/O/logging/JNI; on `AAUDIO_ERROR_DISCONNECTED`, offload `requestStop`/`close`/reopen to a worker thread; call `AAudioStream_getTimestamp()` only from one owner thread while `STARTED`.

### 5.2 Flash Storage I/O (UFS/eMMC, F2FS/ext4) & `lmkd` PSI Protection
- Accumulate writes in userspace to **`64 KiB – 1 MiB`** chunks (`writev(2)` for header + body without extra copies); always loop on partial `write()` and `EINTR`.
- **Per-record `fsync()` hazard**: Single `fsync()` spikes to tens–hundreds of ms on F2FS/ext4 under FTL GC. **`fdatasync(2)` still flushes extent/size metadata whenever `st_size` grows** during streaming appends!
- **Sliding-window writeback experiment.** Only investigate this alternative if device traces show dirty-page stalls or page-cache pressure with the current buffered writer.
  `POSIX_FADV_DONTNEED` silently ignores dirty pages; `sync_file_range()` does not flush metadata. For sliding window `W` (e.g., `4–16 MiB`):
  ```cpp
  // Window N finished: kick async writeback
  sync_file_range(fd, off_N, W, SYNC_FILE_RANGE_WRITE);
  // Wait for previous window N-1 to finish writeback, then evict clean pages
  if (off_N >= W) {
      sync_file_range(fd, off_N - W, W,
                      SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
      posix_fadvise(fd, off_N - W, W, POSIX_FADV_DONTNEED);
  }
  ```
  Combine with coarse periodic `fdatasync()` + mandatory `fsync()` before rollover/`close()`. Check `write()`, `fdatasync()`/`fsync()`, AND `close()` for `ENOSPC`/`EIO` (Linux >= 4.13 `errseq_t` reports async writeback failures here; halt producers immediately — never assume retrying `fsync` saves discarded pages).
- **Never `mmap(MAP_SHARED)` growing recordings**: `ENOSPC` / write past EOF triggers fatal **`SIGBUS`** plus page faults & TLB shootdowns.

### 5.3 Unity IL2CPP P/Invoke & JNI Rules
- **Unity IL2CPP**: Pack recorder-driven per-frame telemetry into one `[StructLayout(LayoutKind.Sequential)]` blittable struct or `NativeArray<T>` (1 P/Invoke/frame, `<= 0.5 ms` main-thread budget). A record the app submits itself (a typed app stream) may take one call per record that copies into a bounded native ring or returns a status; every main-thread recorder call, the app's included, counts against the 0.5 ms. **Never put C# `bool` in interop structs** — .NET/IL2CPP marshals `bool` as 4-byte Win32 `BOOL`, breaking blitting and corrupting C++ 1-byte `bool` (use `byte` or `int32_t` + cross-language `sizeof`/`offsetof` tests). No per-frame `string` (UTF-16->UTF-8 alloc), no managed `T[]` pinning, no capturing lambdas as callbacks (`static` + `[AOT.MonoPInvokeCallback]` held in `static readonly` field), and ban `GC.GetTotalMemory(true)` (stop-the-world GC; `GC.GetTotalMemory(false)` under IL2CPP/Boehm is a lock-free read-only heap query). `[SuppressUnmanagedCodeSecurity]` is a no-op under IL2CPP.
- **JNI from native threads**: Check `GetEnv` first; attach persistent workers once and detach via `pthread_key_create` destructor (exiting attached aborts ART). Cache `NewGlobalRef` `jclass` + `jmethodID`/`jfieldID` in `JNI_OnLoad` (native-attached threads use `BootClassLoader` so `FindClass` fails on app classes). Call `DeleteLocalRef` or `PushLocalFrame`/`PopLocalFrame` in loops, always `ExceptionCheck()`, and **never hold native locks across JNI or Binder IPC**.

---

## 6. Turn review observations into tests

| Observation | Check |
|---|---|
| Extra adapter or container | Trace copies and allocation on the executed path, including destruction. Compare bytes per second and peak retained bytes. |
| Slow callback | Separate CPU work, lock waits, runtime calls and scheduler delays. Pause the consumer and exhaust slots. |
| More wakeups | Compare required sampling cadence with runtime calls and wakeups per delivered sample. Check duplicates, missed samples and stop latency. |
| Unexpected writer growth | Stop collection under load. Check every admission limit, retained capacity, recovery and final counts. |
| Missed vectorization or indirect call | Verify that the linked caller still executes it for the recorded input. Estimate its share of device time before changing source. |

## 7. Verification Harness, Static Tooling & On-Device Profiling Playbook

### 7.1 Zero-Allocation Unit-Test Guard (C++17 Full Overload Set + Linker Wrap)
Overriding only `operator new(size_t)` misses C++17 `std::align_val_t` allocations (e.g., `alignas(64)` types) and C `malloc` inside third-party libs. Combine:
1. **C++17 `operator new`/`delete` (standard, array, `nothrow`, and `std::align_val_t` overloads)** updating primitive `thread_local` counters (never allocate or use `std::function` inside the hook!):
```cpp
// alloc_guard.hpp (link hooks ONLY into host test binaries)
struct ThreadAllocState {
  uint64_t alloc_count = 0;
  uint64_t alloc_bytes = 0;
  uint32_t forbid_depth = 0;
  bool abort_on_alloc = false;
};
inline ThreadAllocState& thread_alloc_state() noexcept {
  thread_local ThreadAllocState s{};
  return s;
}
class ScopedNoAlloc {
 public:
  explicit ScopedNoAlloc(bool abort_now = false) noexcept
      : start_(thread_alloc_state().alloc_count), prev_(thread_alloc_state().abort_on_alloc) {
    auto& s = thread_alloc_state();
    ++s.forbid_depth;
    s.abort_on_alloc = abort_now;
  }
  ~ScopedNoAlloc() noexcept {
    auto& s = thread_alloc_state();
    --s.forbid_depth;
    s.abort_on_alloc = prev_;
  }
  uint64_t count() const noexcept { return thread_alloc_state().alloc_count - start_; }
  ScopedNoAlloc(const ScopedNoAlloc&) = delete;
  ScopedNoAlloc& operator=(const ScopedNoAlloc&) = delete;
 private:
  uint64_t start_;
  bool prev_;
};
```
2. **Linker interposition (Linux / LLD CI only — Apple `ld64` on macOS does not support `--wrap`)**: `-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=posix_memalign` forwarding `__wrap_*` -> counter -> `__real_*` (have `operator new` call `__real_malloc` to avoid double-counting). On macOS host tests, rely on the full C++17 `operator new` overload set (including `std::align_val_t`) or a custom Darwin malloc zone if C-level `malloc` interception is needed.
3. **Clang 20+ RealtimeSanitizer**: Tag callbacks `[[clang::nonblocking]]` and compile host CI with `-fsanitize=realtime -Wfunction-effects` to catch allocations, mutexes, and blocking syscalls automatically.
4. **Clang Thread Safety Analysis**: Compile with `-Wthread-safety -Wthread-safety-beta` + `GUARDED_BY`/`REQUIRES`/`EXCLUDES`.

### 7.2 Inspect a measured hotspot

Run from the repository root with an existing Android build. Set `ANDROID_NDK` to the NDK
used by that build. This example uses the macOS r23b host tools.

```bash
out=artifacts/perf-baseline
mkdir -p "$out"
bin="$ANDROID_NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin"
so=native/build/android/libml2rec.so
ninja -C native/build/android -t commands ml2rec > "$out/commands.txt"
"$bin/clang++" --version > "$out/clang.txt"
"$bin/llvm-readelf" -n -l "$so" > "$out/elf.txt"
"$bin/llvm-nm" -D --defined-only "$so" > "$out/exports.txt"
"$bin/llvm-objdump" -d -C --no-show-raw-insn "$so" > "$out/code.asm"
```

Match the build ID to the device profile. Inspect the hot caller and any inlined code.
Check which branches run with the actual input before changing the source.

Use `clang-tidy` with the Android compilation database for performance and concurrency
diagnostics. Verify the call site, ownership and input rates before classifying a finding.

For a specific translation unit, replay its compile command with separate object and dependency
outputs under `artifacts/`. Add `-Rpass=loop-vectorize`, `-Rpass-missed=loop-vectorize` and
`-Rpass-analysis=loop-vectorize` for loop diagnostics. Redirect diagnostics to a log there.
Check the final linked code after LTO. Use static analysis or `llvm-mca` to investigate a loop
only after locating it in a device profile. These tools cannot measure SDK waits or disk stalls.

### 7.3 On-Device Profiling (Android API 29 x86-64 / Zen 2)
Always profile **release builds** with `<profileable android:shell="true" />` (never `android:debuggable="true"`). Validate major/milestone releases (and disk/sustained-budget changes) through **thermal steady state + file rollover**, and use targeted shorter device checks on the modified paths for minor/patch updates.

#### A. `simpleperf` + Zen 2 Raw PMU Events (USE + TMAM Approximation)
AMD Zen 2 (Family 17h) has **6 programmable core PMCs** + IBS (no Zen 4 `PMCx1A0` top-down register). Keep each `simpleperf stat` run to **≤ 6 events** to avoid counter multiplexing. Verify supported events via `adb shell simpleperf list`.
```bash
# If PMU counters are restricted in dev builds: adb shell setprop security.perf_harden 0

# 1a. Per-thread IPC, branch misses and LLC misses (5 events <= 6 PMCs)
adb shell simpleperf stat -p $(adb shell pidof <pkg>) --per-thread --duration 15 \
  -e cpu-cycles:u,instructions:u,branch-instructions:u,branch-misses:u,cache-misses:u

# 1b. Zen 2 Op-Cache share & load/store dispatch (6 events <= 6 PMCs)
# PMCx0AA (DeDisUopsFromDecoder) defines bit 0 (0x01=x86 dec) & bit 1 (0x02=op-cache); 0x03=both (bits 7:2 reserved).
adb shell simpleperf stat -p $(adb shell pidof <pkg>) --per-thread --duration 15 \
  -e cpu-cycles:u,r01aa:u,r02aa:u,r03aa:u,r0129:u,r0229:u

# 2. On-CPU + Off-CPU (mutex/futex/I/O wait!) call-graph capture (uses NDK -mframe-pointer=non-leaf)
python3 $NDK/simpleperf/app_profiler.py -p <pkg> -lib artifacts/symbols/<build-id> \
  -r "--call-graph fp -e cpu-cycles:u -f 4000 --duration 30 --trace-offcpu"
python3 $NDK/simpleperf/report_html.py -i perf.data -o artifacts/simpleperf_report.html
```
**Zen 2 TMAM Red-Flag Thresholds**: IPC `< 1.0` on compute/pixel loops; branch-miss rate `> 1–2%`; Op-Cache share (`r02aa / r03aa`, or `r02aa / (r01aa + r02aa)`) `< 75–80%` (code bloat / L1i thrash); load/store dispatch (`r0129 / r0229`) store-bound when `ld:st < 2:1` (i.e. `st:ld > 1:2`, exceeding Zen 2's 2-load : 1-store per-cycle dispatch ratio).

#### B. `Perfetto` + NDK `ATrace` (`ATrace_setCounter`, API 29+) + `heapprofd`
Enable daemon on API 29: `adb shell setprop persist.traced.enable 1`.
```protobuf
buffers { size_kb: 65536 fill_policy: RING_BUFFER }
duration_ms: 30000
data_sources {
  config {
    name: "linux.ftrace"
    ftrace_config {
      ftrace_events: "sched/sched_switch"
      ftrace_events: "sched/sched_waking"
      ftrace_events: "power/cpu_frequency"
      ftrace_events: "power/cpu_idle"
      ftrace_events: "thermal/thermal_temperature"
      ftrace_events: "block/block_rq_issue"
      ftrace_events: "block/block_rq_complete"
      ftrace_events: "f2fs/f2fs_sync_file_enter"
      ftrace_events: "f2fs/f2fs_sync_file_exit"
      ftrace_events: "ext4/ext4_sync_file_enter"
      ftrace_events: "ext4/ext4_sync_file_exit"
      atrace_categories: "sched"
      atrace_categories: "freq"
      atrace_categories: "idle"
      atrace_categories: "disk"
      atrace_categories: "camera"
      atrace_categories: "video"
      atrace_categories: "audio"
      atrace_categories: "hal"
      atrace_apps: "<pkg>"
    }
  }
}
data_sources {
  config {
    name: "android.heapprofd"
    heapprofd_config {
      sampling_interval_bytes: 4096
      process_cmdline: "<pkg>"
      shmem_size_bytes: 8388608
      block_client: false   # Keep false during real-time perf runs
    }
  }
}
```
Inspect in `ui.perfetto.dev`: (1) Unity main-thread recording slices `<= 0.5 ms` with zero `S`/`D` lock waits; (2) writer `Uninterruptible Sleep (D)` aligned with `block_rq_*`/`sync_file`; (3) zero steady-state `heapprofd` allocs on callback threads; (4) flat `Private_Dirty` in `/proc/<pid>/smaps_rollup` and near-zero `minflt` delta in `/proc/<pid>/stat`; (5) `thermal_temperature` vs `cpu_frequency` (note: NDK `AThermal_acquireManager` is API 30+, so use Java `PowerManager` thermal listener + `/sys/class/thermal/thermal_zone*/temp` on API 29).

---

## 8. Primary-Source Index
- **CPU / ABI / Compiler**: AMD Pub. #56305 (Zen 2 SOG) & #55803 (PPR); Agner Fog (https://www.agner.org/optimize/); `uops.info` (https://uops.info/table.html); SysV AMD64 psABI (https://gitlab.com/x86-psABIs/x86-64-ABI); Itanium C++ ABI §3.1.1 (https://itanium-cxx-abi.github.io/cxx-abi/abi.html#non-trivial); LLVM Vectorizers, ThinLTO, `llvm-mca`, ThreadSafetyAnalysis, RealtimeSanitizer, Clang-Tidy Checks, `X86ScheduleZnver2.td`; MaskRay ELF/PLT/IFUNC posts (https://maskray.me/); Ulrich Drepper (*How To Write Shared Libraries*, *What Every Programmer Should Know About Memory*).
- **Memory / Containers / Compression**: AOSP `external/jemalloc_new` (`Android.bp`, `TUNING.md`); LLVM Scudo (https://llvm.org/docs/ScudoHardenedAllocator.html); C++ Core Guidelines (`Per.*`, `CP.*`, `R.*`, `E.*`); Google Abseil Performance Hints (https://abseil.io/fast/hints.html), SwissTable (https://abseil.io/about/design/swisstables), TotW; Meta Folly F14 & `ProducerConsumerQueue.h`; Meta VRS (https://github.com/facebookresearch/vrs); Zstd Manual & RFC 8878; LZ4; WG21 P0919R3, P0709R4, P0154R1; NanoLog (USENIX ATC '18); Slotin *Algorithmica*.
- **Concurrency & RT**: Cambridge C/C++11 Mappings (https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html); Erik Rigtorp (`SPSCQueue`, https://rigtorp.se/ringbuffer/); Jeff Preshing (https://preshing.com/); Ross Bencina (*Real-time audio programming 101*); AOSP Bionic (`pthread_cond.cpp`, `pthread_mutex.cpp`, `pthread_rwlock.cpp`, `pthread_setname_np.cpp`); LLVM `libc++` (`__config`, `shared_mutex.cpp`, `deque`, `functional`).
- **Android NDK / I/O / Profiling / LLM Studies**: Android NDK Guides (`abis`, `cpp-support`, `page-sizes`, `perf-jni`, `media`, `camera`, `sensor`, `aaudio`, `tracing`, `simpleperf`, `adpf/thermal`); Perfetto (`android-tracing`, `native-heap-profiler`, `cpu-scheduling`); Linux man7 (`fsync`, `sync_file_range`, `posix_fadvise`, `mmap`, `readv`, `prctl`); Unity IL2CPP & Native Plugins; Brendan Gregg (USE Method); Denis Bakhvalov (*Performance Analysis and Tuning on Modern CPUs*); Google Bloaty.
