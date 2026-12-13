# Performance design and audit checklist

Use this when changing performance-critical code. Audit all applicable paths before a major
release. The target is C++17 `libml2rec.so` on ML2, Android API 29 x86-64, sharing four Zen 2
cores with Unity at 60 Hz and ML perception. See [the design](design.md) §4.5 and decisions
7, 16 and 19. Consult the [technical reference](perf-reference.md) only for a specific question.

**Start with what runs, how often, on whose thread, and how much data moves or stays live.**
LLVM can simplify local operations. It cannot choose our sampling policy, drop a runtime query
safely, set a queue budget, or decide when a recording is durable. Review those decisions first.

For each finding give the file and symbol, affected mode, failure or measured cost, and a way to
verify the fix. Use P0 for real-time, timing, data integrity or safety violations, P1 for measured
budget problems, P2 for a specific hypothesis to test, and P3 for tooling or documentation.
A hard contract can fail by construction even if a short run looks good. A syntax match alone
is never a performance finding.

## 1. Trace the path and its deadlines

- [ ] Map each enabled source through callback, queue, worker, encoder and VRS to disk. Count
  calls, copies and wakeups per second at the configured rates. Include work in platform
  threads and libraries. Check disabled streams, first frame, steady state and shutdown separately.
- [ ] **Unity main thread** stays within 0.5 ms total per frame with 0 B steady-state GC,
  no contended locks and no per-frame runtime queries. Pack recorder telemetry into one
  blittable `Recorder.WriteFrame` call. Include live queries, markers and other recorder calls
  in the same budget. Move heavy start and stop work off-thread. Finish closing at app quit.
- [ ] **Typed app streams** may cross once per app-submitted record. On any thread,
  `AppStream<T>.Write` and `Session::appStreamWrite` must bound claim attempts and copy into
  the native ring or return a status, with no allocation, waiting, runtime calls or VRS work.
  Include every main-thread submission in the same 0.5 ms and 0 B frame budget.
- [ ] **Camera2, image reader, OpenXR hooks and future audio callbacks** perform bounded work
  without waiting, contended locks or per-sample allocation. Follow callees, error paths and
  destructors. Preallocate and prepare slots off-thread. Exercise a preempted consumer, a full
  queue and shutdown during a callback. Count each rejection. No retry loop may wait for a peer.
  Keep logging, I/O, JNI and teardown out of real-time audio callbacks.
- [ ] **Workers** drain at the required rate. Keep allocation bounded and recycled. Check periodic
  keyframes, stats, logging and failure paths for repeated allocation or expensive formatting.
  Rate-limit diagnostics while retaining counters. Keep cold configuration out of steady-state
  cost estimates.

## 2. Protect time and minimize external calls

- [ ] Keep source time, clock domain and capture `t_ns` on CLOCK_MONOTONIC. Use the correct
  XrTime and MLTime conversions on arrival. Never substitute arrival time, infer time from
  order or assume a fixed clock offset. Keep cross-stream interpolation offline. Test clock
  steps, session changes and conversion failure.
- [ ] Preserve the 2 ms eye poll and independent gaze behavior reads. Deduplicate before further
  conversions or IPC. Share a pose lookup only for identical raw timestamps in the same clock,
  session and space with identical query semantics. Preserve exposure time and query time.
- [ ] Count runtime calls and wakeups with each optional source on and off. Bound retries and
  use interruptible monotonic deadlines. Avoid idle polling. Drain Android sensor queues in
  batches and verify the final drain at stop. Leave IMU HAL batching off without a verified flush.
- [ ] Name every thread including the VRS writer. Use scheduler traces before lowering priorities
  of drain, writer or housekeeping threads. Verify that a wall-clock step cannot stall collection
  and that `Session::kickStalledWriter` avoids collecting during active disk I/O.

## 3. Minimize data movement across boundaries

- [ ] Keep pixels and audio out of managed memory. Avoid copying SDK wrappers such as
  `MLCamera.OnRawVideoFrameAvailable`, Pixel Sensor convenience overloads and `MLAudioBuffer`.
  Verify blittable layouts, explicit field widths, padding, `sizeof` and offsets on both sides.
  Use explicit integer flags in place of C# `bool` and root static AOT callbacks.
  Attach JNI worker threads once, cache references and method IDs, release local refs,
  check exceptions and detach on exit. Keep global locks out of IPC.
- [ ] Prefer Camera2 Surface into hardware H.265. Confirm and log the hardware codec name and
  respect the registry session budget. Set `max-bframes = 0`, separate codec config, match by
  presentation time, request sync on start, resume and reconfiguration, and gate dependent
  frames until a keyframe. Require CentreOfExposure when the camera clock is unknown.
  Keep upstream gaps, input misses, metadata timeouts and fallbacks distinguishable.
- [ ] With live off, pay no live-frame cost. Test the independent reader and `camera2_fanout`
  separately. Validate plane lengths and strides, process CPU pixels in one pass and release
  every image on all exits. Count gralloc reads and cached copies separately. For fanout, read
  gralloc once, use the cached slot for encoder input when selected, otherwise feed the encoder
  directly. Try `AMediaCodec_dequeueInputBuffer(..., 0)` once in the callback. Count busy
  drops and never spin. Use bounded output waits on the drain thread.
- [ ] Hold every live lease and force lock contention. Live frames may skip with accounting.
  Ensure recording proceeds and released slots become reusable. Check late metadata, stale
  leases, pose lookup failure and eviction. Test serialized camera closes and clean reopen.

## 4. Bound memory, waits and failure recovery

- [ ] Identify each queue's producers and consumers. Prove publication, slot reuse, lifetime
  and wakeup ordering, including wraparound, cancellation and stop. Never synchronize with
  `volatile`. Use predicate waits and verify lock freedom where callbacks depend on it.
  Keep blocking work outside shared critical sections. Document required handle
  serialization and measure wait time separately from SDK time. Never weaken atomics
  on instruction counts alone.
- [ ] Budget held capacity, pool stride and slots, allocator and record overhead, cached buffers,
  codec buffers and records still in the ordering window. Separate admission thresholds from
  total memory use. Test a stalled writer through every limit, including events and stats.
  Verify bounded retention, reported drops and low-memory alerts. Check recovery after a stall.
- [ ] Build VRS layouts once. Disable VRS compression for compressed video, audio and images.
  Measure telemetry compression changes. Keep writes buffered and sync coarse. Check the
  128 KiB buffer, roughly 1 s flush and 10 s sync cadence, rollover and close. Document kill
  and power-loss windows. Propagate write, flush, rollover and sync failures. Check that
  `DiskSyncThread` advises clean pages away after sync.
- [ ] Check free-space preflight, warning and stop at 256, 512 and 128 MiB respectively.
  Stop producers promptly on permanent write failure or exhausted storage. Journal and warn on
  heat. Hold only the screen-on request while recording. Verify pause as a gap and suspend as a
  recording boundary. A bounded stop must preserve in-flight I/O, avoid self-join or detached
  workers, and report an incomplete close accurately.

## 5. Check what LLVM actually emitted

**Prefer the clearest correct source.** Apply this section when proposing a local optimization,
changing build flags or investigating a measured hotspot. Routine reviews need no assembly dump.

1. Identify the hot symbol, thread, preset, input layout and frequency. State which cost the
   change should remove. First consider eliminating work, reducing copies or batching calls.
2. Read the actual compile **and link** commands for the product build. Record NDK and Clang
   versions, target, effective optimization level, CPU flags and LTO mode. Never infer `-O3` from
   "Release". Compare variants at the same settings, including `-O2` when that is what ships.
3. Inspect the relevant path in the final linked library, including inlined callers and runtime
   guards. Compiler remarks help explain the result. If the code is equivalent, keep the
   simpler source. If it differs, verify the changed path runs on the device and measure it.
4. Keep the change only with evidence for the claimed benefit and unchanged timing, data and
   failure semantics. A new instruction, a vectorization remark or a smaller binary alone
   cannot establish a runtime improvement.

| Candidate | What to check |
|---|---|
| Constant division or remainder | LLVM can fold unsigned `index % Capacity` to a mask for a compile-time power of two. Keep `%` when clear. A runtime live interval may be 3. A mask would change the result. |
| Index types and aliasing | Choose types for valid ranges and overflow semantics. Use `__restrict__` only with a proven non-overlap contract. Check which stride and alias branch executes. |
| Inlining, virtual calls, small struct copies and branches | Look for surviving work in the linked caller. Require evidence before adding forced inlining, branch hints, hand unrolling or intrinsics. |
| Padding, cached indices and container choice | Use queue bounds and ownership to guarantee correctness. Measure cache contention, allocation and memory cost before prescribing cache-line counts or size cutoffs. |

## 6. Verify the build and the result

- [ ] Preserve the supported ISA, NaN sentinels, pose rounding, unwind information and C ABI
  exception handling. Exclude `-ffast-math` and `-ffinite-math-only`. Check dependency flags too.
  Verify only `ml2rec_*` exports, 16 KiB segment alignment, build ID and symbolization against
  the archived unstripped library. Use [native build instructions](../native/AGENTS.md).
- [ ] Run host tests including TSan, ASan/UBSan and `ScopedNoAlloc` for the affected paths.
  Check the allocation guard's coverage, including aligned allocation and calls outside C++
  `operator new`. Verify Unity EditMode allocation and ABI tests. Host tests cannot establish
  device performance.
- [ ] Use the [device workflow](../tools/device/README.md) for heap checks, relevant preset
  and live captures and `ml2rec check --every-frame`. Profile with simpleperf or Perfetto as
  needed. Confirm results on a clean Release build. Compare matched runs and report variability.
- [ ] Record build ID, device and software versions, duration, preset, workload, CPU per core,
  main-thread time including tails and budget misses, app fps, temperature over time, write MB/s,
  queue peaks and drops by cause in the commit or PR. Include callback tails when affected.
  Major or milestone releases and disk I/O or sustained-budget changes require the default
  preset for at least 30 minutes, reaching thermal steady state and crossing a 4 GiB rollover.
  Patch and minor changes and other presets use targeted shorter runs with conditions stated.
