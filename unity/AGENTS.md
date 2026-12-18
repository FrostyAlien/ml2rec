# Unity (C#) instructions

This directory holds the Unity package (`Packages/io.github.frostyalien.ml2rec`, with the recorder sample in `Samples~/Recorder`) and the project that builds the device test app (`Assets/DeviceTest`) and the sample (`Assets/RecorderSample` links to it). C# owns configuration, lifecycle and control. It does not read sensor data: the native core reads the OpenXR streams (eye tracker, head pose, calibration and fit, the rendered views; later face, controller and hands) through the handles `Ml2RecFeature` hands over, and everything high-bandwidth lives in `native/`. The public API is described in `docs/api/csharp.md`.

## Capture path rules
- Never subscribe to `MLCamera.OnRawVideoFrameAvailable`. In SDK 2.6.0 it allocates a managed `byte[]` per plane per frame and copies the pixels into it. Use `OnRawVideoFrameAvailable_NativeCallbackThread` and pass `DataPtr` to native code inside the callback, or capture natively.
- Pixel Sensor: pass the `XrPixelSensorFrame*` from the low-level `GetSensorData` overload straight to native code. Avoid the convenience overload: it copies and allocates metadata on every call.
- Audio (not built yet): never use `MLAudioBuffer`, which allocates a `float[]` per buffer. Capture it natively.
- Structs that cross into native code are blittable, `[StructLayout(LayoutKind.Sequential)]`, and mirrored exactly by a C struct in `native/`. Field order, types and padding are part of the ABI. `NativeMethods.CheckAbi` compares the sizes and field offsets on both sides at start-up.
- Callbacks called from native code are static and marked `[AOT.MonoPInvokeCallback]` (IL2CPP).
- No LINQ, `foreach` over interfaces, boxing, string interpolation, or closures in per-frame code. Allocate in `Start` or on session start.
- One native call per Unity frame (`Recorder.WriteFrame`) records that frame and makes no runtime call; a core thread reads the eye tracker and the head pose. Never read sensor data in C# to pass it down.
- Keep per-frame main-thread code free of locks contended with background threads, and use async lifecycle paths off the main thread for heavy start and stop work (app quit is the exception: `StopForQuit` must block to finish closing).
- Live frames are opt-in and cost nothing unless enabled (`docs/design/decisions/apps.md`, decision 7); keep live-frame work off the main thread, and prefer a GPU zero-copy path over CPU pixel conversion when built.

## Build
- The native library first: `unity/build_native.sh` (`native/AGENTS.md`).
- The device test app: `Unity -batchmode -quit -projectPath unity -executeMethod Ml2Rec.ProjectSetup.Configure`, then `-executeMethod Ml2Rec.ProjectSetup.BuildApk`. The recorder sample: `-executeMethod Ml2Rec.ProjectSetup.BuildSampleApk`. `tools/device/README.md` installs and runs them.

## Tests
Edit mode tests, in batch mode: the resolver against the shared cases, the recorder against a fake native session, the Inspector, the session folder, the world space, the Unity-to-OpenXR coordinate conversions, the OpenXR feature's extensions, app streams, permission requests and the sample's logic. They need no headset and no native library. `-testResults` is relative to the project folder:
`Unity -batchmode -projectPath unity -runTests -testPlatform EditMode -testResults ../artifacts/editmode.xml -logFile artifacts/editmode.log`
Only one Unity may open the project at a time.

## Style
- Use the standard .NET naming conventions.
- Each module gets one assembly definition. Runtime code never references `UnityEditor`.
- Doc comments (`///`) go on public API only. Follow the root comment policy otherwise.

## Platform
Tested on Unity 6000.0.37f1, Magic Leap Unity SDK 2.6.0, OpenXR plugin 1.14.3, IL2CPP, Android x86-64, API 29. The SDK source is in `Library/PackageCache/com.magicleap.unitysdk@*`. Read it before trusting SDK behaviour: several timing and copying details are only visible there.
