# C++17 & Android x86-64 Performance Optimization Guidelines & Audit Reference

> **Purpose**: Deep technical reference manual for `ml2rec` native and Android x86-64 performance work. Use `docs/perf-checklist.md` as the compact fixed design and pre-release audit checklist, and consult specific sections here on demand for hardware numbers, compiler-verified `libc++`/Bionic internals, code patterns, test harnesses, and profiling configs.
>
> **Target Profile**: Real-time C++17 shared libraries (`libml2rec.so`) on **Android 10 (API 29) & API 30+, `x86_64`**, NDK Clang/LLD (`c++_static` / LLVM `libc++`), **4-core AMD Zen 2 mobile/XR SoC** sharing CPU, 4 MiB L3, memory bandwidth, and thermal budget with Unity 60 Hz rendering and ML perception.

---

## 1. CPU Microarchitecture, AMD Zen 2 & Android NDK x86-64 Compiler Flags

### 1.1 Android NDK `x86_64` ABI Baseline vs. AMD Zen 2 Hardware
Compiler-verified via `clang++ --target=x86_64-linux-android29 -###`:
```text
-target-cpu x86-64 -target-feature +sse4.2 -target-feature +popcnt -target-feature +cx16 -tune-cpu generic
```

| Target Flag | Enabled ISA Extensions | Scheduler Model | Impact on 4-Core AMD Zen 2 |
| :--- | :--- | :--- | :--- |
| **NDK `x86_64` default** (`x86-64-v2`) | MMX, SSE–SSE4.2, `POPCNT`, `CMPXCHG16B`, `LAHF-SAHF` | `generic` | 128-bit XMM only; leaves Zen 2's native 256-bit AVX2/FMA pipes 50% idle; lacks `FMA`, `BMI1/2`, `LZCNT`, `F16C`, `MOVBE`, `AES`, `PCLMUL`, `SHA`, `CLZERO`. |
| **`-march=x86-64-v3`** | Adds AVX, **AVX2**, **FMA**, F16C, BMI1/2, LZCNT, MOVBE, XSAVE | `generic` | **Pitfall**: `generic` does not penalize Zen 2's microcoded BMI2 `PDEP`/`PEXT` (~18+ cyc latency, saturates ALU pipes; fixed in Zen 3). |
| **`-march=x86-64-v3 -mtune=znver2`** | Same as `x86-64-v3` | `znver2` | Portable to Haswell+/Zen 1+ hosts while applying Zen 2 scheduling (`X86ScheduleZnver2.td`). |
| **`-march=znver2`** | All `x86-64-v3` + `ADX`, `AES`, `PCLMUL`, `RDSEED`, `SHA`, `CLZERO`, `SSE4A` | `znver2` | **Optimal for device-locked XR hardware**; zero dispatch overhead, full TU AVX2/FMA auto-vectorization (will `SIGILL` on pre-AVX2 CPUs/emulators). |

**Runtime dispatch (when targeting arbitrary `x86_64` Android devices)**:
- Prefer `__attribute__((target("avx2,fma")))` + a one-time init function checking `__builtin_cpu_supports("avx2")` / `cpuid` to populate coarse-grained kernel pointers.
- Avoid ELF IFUNC (`__attribute__((target_clones(...)))`) unless strictly needed: Bionic supports `STT_GNU_IFUNC` only at API >= 29; resolvers execute before `DT_INIT_ARRAY`/TLS init (never touch globals/locks/TLS); interacts poorly with `-fno-plt` and static archives; prevents cross-clone inlining.

### 1.2 AMD Zen 2 Mobile/XR APU Microarchitecture Specs (AMD Pub. #56305, Agner Fog, `uops.info`)
- **L1i**: **32 KiB** (8-way, 64 B line) — halved from Zen 1's 64 KiB to double Op-Cache. Code bloat (excessive inlining, template duplication, cold error paths in hot functions) hurts disproportionately.
- **Op-Cache (μop cache)**: 4,096 μops theoretical, **~2,500 μops effective single-thread**. Modal IC↔OC switching stalls front-end when hot loops overflow Op-Cache.
- **L1d**: **32 KiB** (8-way, 64 B line, 4–5 cyc int load-to-use, 7–8 cyc FP/vec). **L2**: **512 KiB** private unified per core (~12 cyc).
- **L3 Shared Victim Cache**: Desktop Zen 2 CCXs have 16 MiB, **but 4-core/8-thread mobile/XR APUs (Van Gogh/Mero lineage) have only 4 MiB shared L3 across all 4 cores**. A single 1080p NV12 frame (~3.1 MiB) or RGBA frame (~8.3 MiB) processed in multiple CPU passes evicts the 60 Hz renderer and perception working sets from L3. Always fuse CPU pixel operations into a single row-wise pass (2 luma + 1 chroma row ≈ 6–12 KiB stays L1d-resident) and consider streaming stores (`_mm256_stream_si256`) for write-only bulk outputs.
- **Native 256-bit AVX2/FMA**: 2× 256-bit loads + 1× 256-bit store/cycle, 2× 256-bit FMA pipes. **No Intel Skylake-style hard opcode AVX2 downclocking** — Precision Boost 2 manages clocks dynamically via PPT/TDC/EDC/thermals; 256-bit AVX2 finishes work in ~half the cycles (race-to-sleep), typically reducing total energy per frame. Unaligned 256-bit ops have no 32 B split penalty, only 64 B cache-line crossing penalties.
- **TLB**: L1 dTLB = 64 entries (**256 KiB** reach w/ 4 KiB pages); L2 dTLB = 2,048 entries (**8 MiB** reach w/ 4 KiB pages).

### 1.3 Android NDK Clang/LLD Default vs. High-Value Missing Flags
Verified from NDK `build/cmake/flags.cmake` and `clang++ --target=x86_64-linux-android29 -O3 -shared -fPIC -static-libstdc++ -###`:

| Flag | NDK Default | Notes & Audit Action |
| :--- | :---: | :--- |
| `-ffunction-sections -fdata-sections` + `-Wl,--gc-sections` | Yes | Requires `-fvisibility=hidden` to GC non-exported `.so` functions (exported symbols are GC roots). |
| `-Wl,-z,now -Wl,-z,relro` | Yes | Bionic uses eager binding only (no lazy PLT binding). |
| `-funwind-tables` / `-mframe-pointer=non-leaf` | Yes | Keeps `RBP` in non-leaf functions (enabling low-overhead `simpleperf --call-graph fp` at ~0–2% geomean cost) while giving leaf kernels all 15 GPRs; preserves `.eh_frame` for tombstones even under `-fno-exceptions`. |
| `-fexceptions -frtti` | Yes | Keep enabled if core/dependencies (e.g., `vrs_core`, C ABI exception guards) use exceptions or RTTI, and enforce banning `throw`/`dynamic_cast` on hot paths instead. Disable (`-fno-exceptions -fno-rtti`) only in pure exception/RTTI-free binaries. Note: `-fwhole-program-vtables` requires `-flto` and hidden visibility across LTO units. |
| `-fvisibility=hidden -fvisibility-inlines-hidden` | **No** | Eliminates intra-`.so` PLT/GOT overhead, shrinks `.dynsym`, enables `--gc-sections` & LTO optimizations. |
| `-Wl,--version-script=exports.map` + `-Wl,--exclude-libs,ALL` | **No** | Mandatory when linking `c++_static` into a plugin `.so`: `-fvisibility=hidden` does **not** hide symbols pulled from static archives (`libc++_static.a`, `libc++abi.a`, VRS). |
| `-fno-plt` | **No** | Removes dead PLT stubs for external calls (`clock_gettime`, `AMediaCodec_*`, `pthread_*`), replacing `call f@PLT` with `call *f@GOTPCREL(%rip)`. |
| `-flto=thin` (+ `-Wl,--thinlto-cache-dir=...`) | **No** | Pass on both compile & link; enables cross-TU inlining + `-fwhole-program-vtables -fstrict-vtable-pointers`. |
| `-Wl,-z,keep-text-section-prefix` | **No** | Keeps `.text.hot` / `.text` / `.text.unlikely` separated in final `.so` for L1i / Op-Cache locality. |
| `-O2` vs `-O3` | `Release=-O3` | Clang enables both Loop Vectorizer and SLP Vectorizer at `-O2`. `-O3` loosens inline/unroll budgets and can regress Zen 2 Op-Cache hit rate; benchmark both via `simpleperf`. |

**Production CMake template** (omit `-fno-exceptions -fno-rtti` when dependencies such as `vrs_core` or C-ABI guards require them, and never pass `-ffast-math` when code relies on `NaN` sentinels):
```cmake
target_compile_options(ml2rec PRIVATE
  -march=znver2                       # or: -march=x86-64-v3 -mtune=znver2
  -fvisibility=hidden -fvisibility-inlines-hidden
  -fno-plt -flto=thin -Wthread-safety
  -fstrict-vtable-pointers -fwhole-program-vtables
)
target_link_options(ml2rec PRIVATE
  -flto=thin
  -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/ml2rec.map
  -Wl,--exclude-libs,ALL
  -Wl,-z,keep-text-section-prefix
  -Wl,-z,max-page-size=16384
  -Wl,--build-id=sha1
)
```

### 1.4 System V AMD64 ABI, Itanium C++ ABI & Vectorization Patterns
- **Register limits (SysV AMD64 psABI §3.2.3)**: 6 integer/pointer args (`RDI, RSI, RDX, RCX, R8, R9`), 8 XMM args (`XMM0–XMM7`). Trivially-copyable structs `<= 16 B` pass/return in up to 2 registers; `> 16 B` spill to stack.
- **Itanium C++ ABI §3.1.1 ("non-trivial for the purposes of calls")**: Any type with a non-trivial copy/move ctor or destructor (even 8-byte `std::unique_ptr<T>`) cannot pass/return in registers across non-inlined calls — caller spills to stack and passes hidden pointer. Use `T*`, `const T&`, or trivial `<= 16 B` spans across non-inlined boundaries; for private internal RAII handles, `[[clang::trivial_abi]]` overrides this safely within a hidden-visibility `.so`.
- **C++17 branch hints** (`[[likely]]`/`[[unlikely]]` are C++20):
  ```cpp
  #define ML2_LIKELY(x)        __builtin_expect(!!(x), 1)
  #define ML2_UNLIKELY(x)      __builtin_expect(!!(x), 0)
  #define ML2_UNPREDICTABLE(x) __builtin_unpredictable(!!(x))
  ```
- **Vectorization blockers & fixes**:
  1. Pointer aliasing -> `__restrict__` on non-overlapping pointer parameters.
  2. `uint32_t` loop counter -> signed `ptrdiff_t` / `int` (enables LLVM SCEV `nsw` monotonic-stride proof).
  3. Integer `/` or `%` -> power-of-2 bitmask `& (cap - 1)`, compile-time constants, or hoisted `libdivide`.
  4. FP reduction associativity -> local `#pragma clang loop vectorize(enable) interleave(enable)` / `#pragma clang fp reassociate(on)` (avoid TU-wide `-ffast-math`).
  5. Per-sample virtual calls / logging / `std::min` ref aliasing -> hoist virtual dispatch to batch granularity (`process(span)`), keep cold paths in `[[gnu::cold, gnu::noinline]]`.
  6. NV12/YUV/RGBA conversions -> auto-vectorization loses 2–5× due to bi-planar 4:2:0 upsampling & cross-lane shuffles; use `libyuv` AVX2 or explicit `<immintrin.h>` AVX2 intrinsics verified via `llvm-mca -mcpu=znver2`.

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
  - **Secondary Cache cap = `2 MiB`** (`DefaultMaxEntriesCount = 32`, `DefaultMaxEntrySize = 2 MiB`): any allocation **> 2 MiB** (e.g., 1080p NV12 ≈ 3.1 MiB, RGBA ≈ 8.3 MiB, 4 MiB write buffer) **always** runs `mmap` + `mprotect` + `munmap` + full-core TLB shootdowns + hundreds/thousands of minor page faults!

### 2.2 Compiler-Verified `libc++` (`c++_static`, ABI v1, `x86_64-linux-android29`) Traps
Verified via `static_assert` against both NDK r23b (`23.1.7779620`, Clang 12.0.8, bundled with Unity `6000.0.37f1`) and NDK r29 (Clang 20):

| Facility | Verified Layout / Cutoff | Hidden Allocation / Latency Hazard | Zero-Alloc Alternative |
| :--- | :--- | :--- | :--- |
| **`std::string`** | `sizeof == 24 B`, SSO = **22 chars + `\0`** | Length `>= 23` heap-allocates; passing literals/`string_view` to `const std::string&` allocates temporary; copy ctor is non-`noexcept`. | `std::string_view` on warm APIs; dense integer/enum IDs on hot paths. |
| **`std::function`** | `sizeof == 48 B`, `alignof == 16`, `__buf_ == 32 B` (8 B vptr -> **24 B max capture**; **16 B** if `alignof == 16`) | Capture > 24 B **OR capturing ANY type lacking `is_nothrow_copy_constructible`** (e.g., `std::string`, `std::vector`) silently calls `operator new` even at 8 B! Moving SBO invokes virtual `__clone`. | `void (*fn)(void*, ...)` + `void* ctx`; template callable; non-owning `FunctionRef` (16 B); owned `InplaceFunction<Sig, N>` with `static_assert`. |
| **`std::deque` / `std::queue`** | Block size = `sizeof(T) < 256 ? 4096 / sizeof(T) : 16` | 1-element `std::queue<int>` allocates a **4 KiB** block + map; 1 KiB struct allocates **16 KiB**/chunk; dynamic block alloc/free in steady state. | Fixed power-of-2 circular ring buffer. |
| **`std::list` / `std::map` / `std::unordered_map`** | `list<int>` 24 B/node; `map<int,int>` 40 B/node; `unordered_map<u64,u64>` 32 B/node + bucket array | 1 `malloc`/`free` per element, pointer chasing, TLB thrash; **C++17 `unordered_map` lacks heterogeneous lookup** (P0919R3 is C++20) -> `find("lit")`/`find(sv)` constructs temporary `std::string`. | Direct `std::array` index, flat sorted/linear vector (`N <= 64`), or fixed/SwissTable open-addressed hash map. |
| **`std::vector`** | `2×` geometric growth | Missing `reserve()`; custom dtor or non-`noexcept` move ctor triggers `move_if_noexcept` **silent deep-copy**; `resize(n)` zero-fills multi-MB buffers before overwrite; `clear()` retains peak capacity forever. | Hoist to member + `reserve()` + capacity cap; `static_assert(is_nothrow_move_constructible_v<T>)`; pre-allocated uninitialized byte pool for frames. |
| **`std::shared_ptr`** | `sizeof == 16 B`, separate control block 32 B | 2 allocs without `make_shared`; `make_shared` + `weak_ptr` pins entire `sizeof(T)` allocation until all `weak_ptr`s die; atomic `LOCK XADD` refcount bouncing; last-ref drop calls `free()` on RT thread. | `BufferPool` + RAII `BufferLease` (slot index) or `unique_ptr` with stateless/pool functor deleter; pass `const T&`/`T*` to non-owners. |
| **`std::ostringstream` / `to_string` / `regex` / `throw`** | `ostringstream` locks global `std::locale`; `throw` calls `__cxa_allocate_exception` (`malloc` + global mutex) | Hidden heap allocs, lock contention, unbounded unwind latency. **NDK r23b (Clang 12.0.8) caveat**: `<charconv>` `std::to_chars` supports **integers only** (floats need NDK r25+/LLVM 14+; use stack `char[]` + `snprintf` for floats on r23b). | Return status enums on hot paths; stack `char[]` + `to_chars`/`snprintf` on cold paths; defer log formatting off hot threads. |

### 2.3 Data-Oriented Design (DOD), Pre-Faulting & Memory Accounting
- **Struct packing without `__attribute__((packed))`**: Sort members descending by alignment (`int64_t`/`double`/`void*` -> `int32_t`/`float` -> `int16_t` -> `uint8_t`/`bool`), add explicit zero-initialized `reserved` pad fields (prevents uninitialized garbage leaking into recordings or hurting compression), verify via `pahole`, `#pragma clang diagnostic warning "-Wpadded"`, and `static_assert(sizeof(T) == ...)`.
- **AoS vs. SoA vs. AoSoA**: AoS for whole-record serialization/random lookup; SoA for scanning/filtering a subset of fields or AVX2 8-wide float transforms; AoSoA (block 8/16) for multi-field SIMD while keeping prefetch streams & dTLB bounded.
- **Hot/Cold splitting**: Isolate 60–1000 Hz state (ring indices, drop counts, active flag, latest `t_ns`, pool head) into 1–2 cache lines (64–128 B); keep cold `std::string` names, VRS schemas, calibration matrices, and error text in a separate cold struct.
- **Pre-faulting & Android `lmkd`**: Touching an unfaulted 8 MiB buffer incurs `8 MiB / 4 KiB = 2,048` minor faults (~4–20 ms, blowing a 16.67 ms frame). Allocate all fixed pools on a background start thread and pre-fault before starting producers:
  ```cpp
  for (std::size_t off = 0; off < total_bytes; off += 4096) {
      static_cast<volatile std::uint8_t*>(base)[off] = 0;
  }
  ```
  *(Note: `mlock()` fails on standard Android apps because `RLIMIT_MEMLOCK` is typically 64 KiB; pre-faulting + active slot recycling keeps hot pages resident.)*
- **Held-bytes accounting**: Budget `capacity()`, full pool `slots * aligned_stride`, allocator rounding (`malloc_usable_size`), 4 KiB page granularity, Scudo Secondary Cache (up to 64 MiB), and VRS/codec buffers. Monitor `/proc/<pid>/smaps_rollup` (`Private_Dirty`, `Pss`, `SwapPss`) and `/proc/<pid>/stat` (`minflt`). Wire Android `onTrimMemory` to health alerts; call `mallopt(M_PURGE, 0)` only *after* Stop finishes freeing pools, never during recording.

---

## 3. Data Structures, Zero-Copy Pipelines, Compression & Logging

### 3.1 Container Crossovers (64 B Cache Line = 8 `uint64_t` Keys)
| Working Set & Pattern | Optimal C++17 Choice | Why |
| :--- | :--- | :--- |
| Bounded dense IDs (`0..63`) | `std::array<T, kMaxId>` direct index | $O(1)$, 0 hash, 0 branch, 0 alloc. |
| Small dynamic/static lookup (`N <= 16–64`) | Contiguous `std::array`/`std::vector` linear scan (split `keys[]`/`vals[]` SoA) | 4 cache lines (256 B) streamed in L1d beats hash compute, branchy `lower_bound`, and pointer chasing (Abseil Hints; Carruth). |
| Medium sorted static (`N ~ 64–4096`) | Sorted flat vector + branchless `cmov` binary search (linear tail `N <= 8–16`) | Eliminates ~50% data-dependent branch mispredictions in `std::lower_bound` (Slotin, *Algorithmica*). |
| Dynamic lookup (`N > 32`) | Open-addressed flat hash map (SwissTable / Folly F14 / fixed power-of-2 open-addressed table) | SSE2 16-way 1-byte control-tag probing, ~1 B metadata/slot, 85–87.5% load, 2–3× faster than `std::unordered_map`. |
| Bounded FIFO / PTS frame matcher | Fixed power-of-2 ring buffer (`idx & (cap - 1)`); or small flat array with $O(1)$ swap-and-pop | Eliminates `std::deque` 4 KiB chunks, `std::map` node allocs, and `vector::erase(begin())` $O(N)$ `memmove`. |

### 3.2 Zero-Copy Buffer Ownership & Wire Serialization
- **Preferred handoff**: Pre-allocated `BufferPool` with lock-free `uint32_t` index freelist returning a 16-byte move-only RAII `BufferLease { BufferPool* pool; uint32_t slot_idx; }` (returns slot on destroy; drop-and-count when empty). Alternative: `std::unique_ptr<uint8_t[], PoolDeleter>` with stateless/pool functor deleter (never function-pointer deleter, which doubles size to 16 B and blocks inlining).
- **Strict-aliasing-safe serialization**: Enforce `static_assert(std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T> && sizeof(T) == ...)` and read/write via `std::memcpy` (compiles to direct `mov` at `-O2`, avoiding `reinterpret_cast` UB). Pre-compute VRS `AutoDataLayout` / fixed offsets once per stream; assert little-endian at compile time (`__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__`).

### 3.3 Compression Tradeoffs (LZ4 vs. Zstd vs. Raw)
From `facebook/zstd` & `lz4/lz4` Silesia benchmarks and RFC 8878:
- **Raw (`CompressionPreset::None`)**: Mandatory for H.265, Opus, JPEG (already ~7.9–8.0 bits/byte entropy; note vendored VRS `CompressionPreset::Default` is **`ZstdFaster` (level `-1`)** — not `LZ4_FAST` as older comments claim — and `RecordFileWriter::writeRecordsSingleThread` constructs a local `vrs::Compressor` per write batch that reuses `zstdContext_`/`lz4Context_` across records in that batch and skips payloads `< 250 B`; keep upstream VRS unpatched by default unless profiling shows writer allocator churn), tiny unbatched records `< 256–512 B` (Zstd RFC 8878 frame header = 9–25 B, LZ4 = 7–15 B), and low-rate telemetry (`< 1–2 MB/s`, measure before changing).
- **LZ4 (`fast`)**: ~2.10× ratio, ~675–780 MB/s desktop single-core, **16 KiB `LZ4_stream_t` fits completely inside Zen 2's 32 KiB L1d**. Best live on-device choice when CPU/cache is tight.
- **Zstd Level 1 (`zfast`) / `--fast=1..3`**: ~2.24–2.90×, ~510–670 MB/s; default `windowLog=19` allocates ~1–2 MiB — **clamp `ZSTD_c_windowLog` (14–16)** for bounded small blocks so tables fit L2. Never run Zstd levels `> 1–3` live on a 4-core headset.
- **Mandatory context reuse**: One-shot `ZSTD_compress()` allocates/frees a multi-hundred-KiB `ZSTD_CCtx` on every call; `LZ4_compress_default()` zeroes 16 KiB on every call. Keep **one persistent `ZSTD_CCtx` per writer thread** (`ZSTD_compressCCtx` / `ZSTD_initStaticCCtx`) or **`LZ4_stream_t`** (`LZ4_compress_fast_extState_fastReset`) + **one pre-allocated scratch output buffer** (`max(ZSTD_compressBound, LZ4_compressBound)`).

### 3.4 Deferred-Formatting Logging & I-Cache Isolation
- Follow NanoLog/Quill principles: hot threads push `(t_ns, event_id, raw_scalars)` into a pre-allocated SPSC binary ring buffer (~8 ns, 0 formatting, 0 allocs); cold threads or offline tools format text.
- Short-circuit runtime log levels with `if (ML2_UNLIKELY(g_log_level.load(std::memory_order_relaxed) <= kDebug))` before argument evaluation, and route cold error/drop handlers to `[[gnu::cold, gnu::noinline]]` functions.

---

## 4. Concurrency, x86-64 TSO & Android API 29 Real-Time Threading

### 4.1 x86-64 TSO vs. C++17 Atomic Codegen (Zen 2)
x86-64 TSO preserves Load→Load, Load→Store, Store→Store, and multi-copy atomicity; the **only** hardware reordering is **Store→Load** to distinct addresses (48-entry Store Queue on Zen 2).

| C++17 Atomic Op | `relaxed` | `acquire` / `release` | `seq_cst` | Zen 2 Cost |
| :--- | :--- | :--- | :--- | :--- |
| **Load** | `MOV` | `MOV` (compiler barrier) | `MOV` | ~4–5 cyc, 0 fence. |
| **Store** | `MOV` | `MOV` (compiler barrier) | **`XCHG [mem], reg`** (or `MOV+MFENCE`) | `MOV`: ~1 cyc. `XCHG`: implicit `LOCK`, drains entire store queue + RFO (~15–30+ cyc uncontended, 100+ cyc contended). |
| **RMW** (`fetch_add`, `exchange`, `CAS`) | `LOCK XADD`/`CMPXCHG` | Identical (`LOCK`) | Identical (`LOCK`) | Always full barrier + store-queue drain + RFO regardless of ordering! |

- **Single-writer counter trick (zero `LOCK`)**: `drops.fetch_add(1, relaxed)` still emits `LOCK XADD`. If only one thread writes `drops` and a stats thread reads it, `drops.store(drops.load(relaxed) + 1, relaxed)` emits `MOV + ADD + MOV` (~1 cyc, 0 `LOCK`, 100% data-race-free in C++17).
- **When `seq_cst` IS mandatory**: Dekker Store→Load sleep/wake handshakes (Producer: `store(write_idx)` then `load(sleeping)`; Consumer: `store(sleeping)` then `load(write_idx)`). Without `seq_cst` (or a mutex) on **both** sides, x86-TSO causes permanent lost wakeups.
- **16-byte atomics**: Always assert `static_assert(std::atomic<T>::is_always_lock_free)`. Even with `+cx16`, 16-byte `std::atomic` loads/unaligned structs can route to `libatomic` locks.

### 4.2 False Sharing, Rigtorp SPSC & `libc++` `std::shared_mutex` Trap
- **4-way cache-line isolation (Erik Rigtorp `SPSCQueue`)**:
  ```cpp
  inline constexpr std::size_t kCacheLineSize = 64; // NDK r27c Clang 18 lacks std::hardware_destructive_interference_size
  alignas(kCacheLineSize) std::atomic<std::uint64_t> write_idx_{0};
  alignas(kCacheLineSize) std::uint64_t read_idx_cache_{0};   // separated from write_idx_ so consumer reads don't downgrade this line
  alignas(kCacheLineSize) std::atomic<std::uint64_t> read_idx_{0};
  alignas(kCacheLineSize) std::uint64_t write_idx_cache_{0};
  ```
  Refresh `read_idx_cache_` (`read_idx_.load(acquire)`) only when cached view is full; refresh `write_idx_cache_` (`write_idx_.load(acquire)`) only when cached view is empty. **Mandatory**: consumer must store `read_idx_.store(r + 1, release)` (not `relaxed`) so producer's next lap cannot overwrite unread slot memory!
- **Why `std::shared_mutex` loses on Android `libc++`**: Verified in `libcxx/src/shared_mutex.cpp` — `__shared_mutex_base` contains an internal `std::mutex __mut_` + two condvars, locking and unlocking `__mut_` **twice** per `shared_lock` (`lock_shared` AND `unlock_shared`). Even native `pthread_rwlock_t` bounces cache lines via `LOCK CMPXCHG` on reader count. Use `std::mutex` for short critical sections or atomic/double-buffered snapshots for hot reads.
- **Why to reject custom MPMC CAS queues**: Pointer queues need SMR (Hazard Pointers/EBR) to prevent ABA/UAF; even Vyukov's bounded MPMC queue stalls spinning on a slot sequence number if the owning producer is preempted by Linux CFS on a busy 4-core CPU. Use per-stream wait-free SPSC (fan-in on consumer) for RT callbacks and short-locked bounded rings with batched swap/drain for multi-producer control/events.

### 4.3 Critical Android API 29 Blocking, Clock & Threading Rules
- **API 29 `std::condition_variable::wait_for` `CLOCK_REALTIME` bug**: Verified in LLVM `libc++` `<__config>` — `_LIBCPP_HAS_COND_CLOCKWAIT` is gated on `__ANDROID_API__ >= 30`. On API 29, `wait_for`/`wait_until` converts to `system_clock` and calls `pthread_cond_timedwait` (`CLOCK_REALTIME`), **freezing on backward NTP/wall-clock steps** (including inside third-party libs like VRS!).
  - **Fix**: Wrap `pthread_cond_t` initialized with `pthread_condattr_setclock(&attr, CLOCK_MONOTONIC)` (supported since API 21 -> Linux `FUTEX_WAIT_BITSET_PRIVATE` on `CLOCK_MONOTONIC`) and compute deadlines via `clock_gettime(CLOCK_MONOTONIC, &ts)`, OR use `eventfd` + `poll(2)`/`epoll_wait(2)`.
- **Bionic has no `FUTEX_REQUEUE` wait-morphing**: Verified in `bionic/libc/bionic/pthread_cond.cpp` (`__pthread_cond_pulse` calls `__futex_wake_ex` directly). Always **unlock before `notify_one()`** (when object destruction is synchronized after `join()`) to avoid hurry-up-and-wait futex collisions; always wait with `while (!pred())`; coalesce wakeups (notify only on empty->non-empty or sleeping consumer).
- **Thread naming (`ERANGE` trap)**: Linux `TASK_COMM_LEN == 16` (15 visible chars + `\0`). Bionic `pthread_setname_np` returns `ERANGE` and silently leaves threads unnamed if `strlen >= 16`. Enforce `static_assert(sizeof(name) <= 16)` on every thread (including VRS via `setInitCreatedThreadCallback`).
- **Required periodic polls vs. idle polling**: Ban idle `sleep_for(1ms)` loops. For required hardware polls (e.g., 2 ms eye tracker), use `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_ts, nullptr)` advancing `next_ts` to avoid drift (default 50 µs CFS `timer_slack` is power-friendly; widen housekeeping threads with `prctl(PR_SET_TIMERSLACK, ...)`).
- **Clean bounded shutdown**: Never `detach()`; never block indefinitely in `AMediaCodec_dequeueOutputBuffer(..., -1)`; stop order = stop/fence producers -> signal EOS/stop -> wake monotonic waits -> `join()` all threads (never self-join from failing writer thread) -> close codec & flush/close VRS -> destroy sync objects.

---

## 5. Android NDK Pipelines, Flash Storage I/O & Unity/JNI Boundaries

### 5.1 Native Media, Camera & Sensor APIs (API 29 Specifics)
- **Camera2 -> `AMediaCodec`**: Zero-copy Surface (`AMediaCodec_createInputSurface`, `COLOR_FormatSurface`) preferred. When CPU access via `AImageReader` is required, note that NDK r23b/API 29 `AImageReader_new` is already equivalent to `AImageReader_newWithUsage(..., AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, ...)` (call `AImageReader_newWithUsage` only when custom usage flags are needed, and never omit `CPU_READ_OFTEN` when CPU reads are required or buffers may be uncached/WC and 10× slower); always inspect `rowStride`, `pixelStride`, and `plane_data_length` on all 3 planes of `YUV_420_888`, convert in a single pass, and `AImage_delete()` on every exit path. Check `ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE` before interpreting timestamps.
- **`AMediaCodec` API 29 gotchas**:
  - `AMEDIAFORMAT_KEY_MAX_B_FRAMES` and `AMEDIACODEC_BUFFER_FLAG_KEY_FRAME` were added to NDK headers in API 34; on API 29 pass literal `"max-bframes"` (`0`) and `constexpr uint32_t kKeyFrameFlag = 1u;`.
  - Verify hardware acceleration at startup via Java API 29 `MediaCodecInfo.isHardwareAccelerated()` / `!isSoftwareOnly()`, instantiate by vendor name, and assert `AMediaCodec_getName()` is neither `OMX.google.*` nor `c2.android.*`.
  - Sync mode: use bounded timeout (e.g., `10'000` µs), never `0` (spin) or `-1` (hang). Async mode (`AMediaCodec_setAsyncNotifyCallback`, API 28): never mix with `dequeue*`; **must re-call `AMediaCodec_start()` after `AMediaCodec_flush()`**; never call `stop()`/`delete()` or acquire teardown locks inside callbacks (ABBA deadlock).
  - Separate `AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG` (VPS/SPS/PPS) and match output buffers to capture metadata strictly by `presentationTimeUs`.
- **`ASensorManager` & `AAudio`**: Use `ALooper_pollOnce` + `while (ASensorEventQueue_getEvents(q, buf, 32) > 0)` batch drain (note API 29 NDK lacks `ASensorEventQueue_flush`). In AAudio callbacks: zero alloc/lock/I/O/logging/JNI; on `AAUDIO_ERROR_DISCONNECTED`, offload `requestStop`/`close`/reopen to a worker thread; call `AAudioStream_getTimestamp()` only from one owner thread while `STARTED`.

### 5.2 Flash Storage I/O (UFS/eMMC, F2FS/ext4) & `lmkd` PSI Protection
- Accumulate writes in userspace to **`64 KiB – 1 MiB`** chunks (`writev(2)` for header + body without extra copies); always loop on partial `write()` and `EINTR`.
- **Per-record `fsync()` hazard**: Single `fsync()` spikes to tens–hundreds of ms on F2FS/ext4 under FTL GC. **`fdatasync(2)` still flushes extent/size metadata whenever `st_size` grows** during streaming appends!
- **Sliding-window writeback + page-cache eviction (prevents `balance_dirty_pages` stalls & Android 10 `lmkd` PSI eviction of Unity `.so` pages)**:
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

## 6. AI Slop Taxonomy & Empirical Evidence

Empirical LLM C++ efficiency studies — **EffiBench** (Huang et al., 2024: GPT-4 averaged **3.12× slower**, worst **13.89× time** / **43.92× memory**), **EffiBench-X** (2025: lower relative efficiency in C++/Go/Java than Python), **EvalPerf** (2024), **PIE** (2023), and **GitClear** — show LLMs default to "Python/Java-style C++" optimizing syntactic plausibility rather than hardware cost models:

1. **Allocation & Copy Slop**: Pass-by-value containers, `for (auto x : vec)` / `for (const pair<K,V>& : map)`, defensive `std::vector<uint8_t>` clones at every layer, loop-local containers, eager `ostringstream`/`to_string` before log-level check, `std::regex` in loops, `return std::move(local);` (`-Wpessimizing-move`), `const T local; return local;` (`performance-no-automatic-move`), missing `noexcept` move ctors.
2. **STL Misuse Slop**: `std::unordered_map`/`std::map`/`std::list` for tiny tables, `std::queue` (`deque`) for real-time queues, `std::shared_ptr` as default pointer, `std::function` in per-sample hooks, `std::endl` per-line flush, `emplace_back` invoking `explicit` constructors silently (Abseil TotW #112).
3. **Concurrency Theater**: Coarse `std::mutex` across I/O/IPC/callbacks, default `seq_cst` atomics with false sharing, `std::shared_mutex` on short reads, `volatile` sync (UB), `sleep_for(1ms)` polling, `std::async` discarded `future` blocking on destruct, broken DCLP, `notify_one()` while holding lock, predicate-less `wait()`, unnamed `lock_guard{m};`, `system_clock`/`CLOCK_REALTIME` timeouts.
4. **Abstraction & Architecture Slop**: Multi-layer `Adapter -> Normalizer -> Envelope -> Record` copy chains, per-sample virtual/RTTI dispatch, extra intermediate threads/caches adding wakeups & latency, unbounded queues with no backpressure/drop count, `catch (...) {}` error swallowing, buggy manual SIMD / `always_inline` code bloat.
5. **Platform & I/O Slop**: Tiny unbuffered `write()` / per-record `fsync()`, ignoring short writes/`EINTR`, double-compressing H.265/Opus/JPEG, blocking/locking inside AAudio/Camera callbacks, hot-path `stringstream`/`stod` (C locale lock) or DOM JSON.

---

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

### 7.2 Compiler Optimization Remarks & Static Pipeline Simulation
```bash
# Vectorization & inlining remarks with exact file:line:col
clang++ --target=x86_64-linux-android29 -std=c++17 -O2 -march=znver2 \
  -gline-tables-only -gcolumn-info \
  -Rpass=loop-vectorize -Rpass-missed='loop-vectorize|inline' -Rpass-analysis=loop-vectorize \
  -fsave-optimization-record -c hot_kernel.cpp -o hot_kernel.o

# Zen 2 static pipeline simulation (llvm-mca is installed via Homebrew/system LLVM, not NDK)
# Wrap loop with: asm volatile("# LLVM-MCA-BEGIN k" ::: "memory"); ... "# LLVM-MCA-END k"
clang++ --target=x86_64-linux-android29 -std=c++17 -O2 -march=znver2 -S hot_kernel.cpp -o hot_kernel.s
llvm-mca -mcpu=znver2 --timeline --resource-pressure --bottleneck-analysis hot_kernel.s
```

### 7.3 On-Device Profiling (Android API 29 x86-64 / Zen 2)
Always profile **release builds** with `<profileable android:shell="true" />` (never `android:debuggable="true"`). Validate major/milestone releases (and disk/sustained-budget changes) through **thermal steady state + file rollover**, and use targeted shorter device checks on the modified paths for minor/patch updates.

#### A. `simpleperf` + Zen 2 Raw PMU Events (USE + TMAM Approximation)
AMD Zen 2 (Family 17h) has 6 programmable core PMCs + IBS (no Zen 4 `PMCx1A0` top-down register). Verify supported events via `adb shell simpleperf list`.
```bash
# If PMU counters are restricted in dev builds: adb shell setprop security.perf_harden 0

# 1. Per-thread IPC, branch misses, cache misses, & Zen 2 Op-Cache ratio (r01aa=x86 dec, r02aa=op-cache, r07aa=all)
adb shell simpleperf stat -p $(adb shell pidof <pkg>) --per-thread --duration 15 \
  -e cpu-cycles:u,instructions:u,branch-instructions:u,branch-misses:u,cache-misses:u,r01aa:u,r02aa:u,r07aa:u

# 2. On-CPU + Off-CPU (mutex/futex/I/O wait!) call-graph capture (uses NDK -mframe-pointer=non-leaf)
python3 $NDK/simpleperf/app_profiler.py -p <pkg> -lib artifacts/symbols/x86_64 \
  -r "--call-graph fp -e cpu-cycles:u -f 4000 --duration 30 --trace-offcpu"
python3 $NDK/simpleperf/report_html.py -i perf.data -o artifacts/simpleperf_report.html
```
**Zen 2 TMAM Red-Flag Thresholds**: IPC `< 1.0` on compute/pixel loops; branch-miss rate `> 1–2%`; Op-Cache share (`r02aa / r07aa`) `< 75–80%` (code bloat / L1i thrash); load/store dispatch (`r0129` / `r0229`) store-bound beyond 2:1 ld:st ratio.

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
- **Android NDK / I/O / Profiling / LLM Studies**: Android NDK Guides (`abis`, `cpp-support`, `page-sizes`, `perf-jni`, `media`, `camera`, `sensor`, `aaudio`, `tracing`, `simpleperf`, `adpf/thermal`); Perfetto (`android-tracing`, `native-heap-profiler`, `cpu-scheduling`); Linux man7 (`fsync`, `sync_file_range`, `posix_fadvise`, `mmap`, `readv`, `prctl`); Unity IL2CPP & Native Plugins; Brendan Gregg (USE Method); Denis Bakhvalov (*Performance Analysis and Tuning on Modern CPUs*); Google Bloaty; EffiBench (`arXiv:2402.02037`), EffiBench-X (`arXiv:2505.13004`), EvalPerf (`arXiv:2408.06450`), PIE (`arXiv:2302.07867`).
