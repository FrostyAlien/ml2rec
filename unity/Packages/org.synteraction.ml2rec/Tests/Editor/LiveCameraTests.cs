using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Ml2Rec.Native;
using NUnit.Framework;
using UnityEngine;

namespace Ml2Rec.Tests
{
    public sealed class LiveCameraTests
    {
        static readonly Func<string, bool> PermissionGranted = Recorder.PermissionGranted;

        [TearDown]
        public void TearDown() => Recorder.PermissionGranted = PermissionGranted;

        [Test]
        public unsafe void ConfigMatchesTheNativeLayout()
        {
            Assert.AreEqual(16u, NativeMethods.AbiVersion);
            Assert.AreEqual(24, sizeof(NativeLiveCameraConfig));
            string[] names = { "Width", "Height", "Fps", "LiveWidth", "LiveHeight", "IntervalFrames" };
            for (int i = 0; i < names.Length; ++i)
                Assert.AreEqual(i * 4, Marshal.OffsetOf<NativeLiveCameraConfig>(names[i]).ToInt32());

            var defaults = new LiveCameraConfig().Native;
            Assert.AreEqual(1440u, defaults.Width);
            Assert.AreEqual(1080u, defaults.Height);
            Assert.AreEqual(30f, defaults.Fps);
            Assert.AreEqual(0u, defaults.LiveWidth);
            Assert.AreEqual(0u, defaults.LiveHeight);
            Assert.AreEqual(1u, defaults.IntervalFrames);
            var custom = new LiveCameraConfig
            {
                Width = 1280, Height = 720, Fps = 29.97f, LiveWidth = 640, LiveHeight = 360, IntervalFrames = 3,
            }.Native;
            Assert.AreEqual(1280u, custom.Width);
            Assert.AreEqual(720u, custom.Height);
            Assert.AreEqual(29.97f, custom.Fps);
            Assert.AreEqual(640u, custom.LiveWidth);
            Assert.AreEqual(360u, custom.LiveHeight);
            Assert.AreEqual(3u, custom.IntervalFrames);
            var states = new[] { LiveCameraState.Idle, LiveCameraState.Starting, LiveCameraState.Running,
                LiveCameraState.Paused, LiveCameraState.Failed, LiveCameraState.Stopped };
            for (int i = 0; i < states.Length; ++i) Assert.AreEqual((uint)i, (uint)states[i]);
        }

        [Test]
        public void CameraBeforeRecorderNeedsPermissionButNoRecordingConsent()
        {
            Assert.Throws<PlatformNotSupportedException>(() => new LiveCamera());
            var fake = new FakeCamera();
            using var camera = new LiveCamera(fake);
            string requested = null;
            Recorder.PermissionGranted = permission => { requested = permission; return false; };
            Assert.Throws<InvalidOperationException>(() => camera.Start());
            Assert.Throws<InvalidOperationException>(() => camera.StartAsync());
            Assert.AreEqual("android.permission.CAMERA", requested);
            Assert.IsEmpty(fake.Calls);
            Recorder.PermissionGranted = _ => true;
            Assert.AreEqual(LiveCameraState.Idle, camera.State);
            Assert.AreEqual(Status.Ok, camera.Start());
            Assert.AreEqual(LiveCameraState.Starting, camera.State);
            Assert.IsFalse(camera.TryAcquireLatestFrame(out _));
            fake.State = LiveCameraState.Running;
            fake.Attached = true;
            Assert.AreEqual(LiveCameraState.Running, camera.GetState(out bool attached));
            Assert.IsTrue(attached);
            fake.Attached = false;
            fake.State = LiveCameraState.Failed;
            Assert.AreEqual(LiveCameraState.Failed, camera.State);
            camera.Pause();
            camera.Pause();
            Assert.AreEqual(LiveCameraState.Paused, camera.State);
            fake.AsleepNs = 500000000;
            Assert.AreEqual(fake.AsleepNs, camera.Resume());
            Assert.AreEqual(0, camera.Resume());
            Assert.AreEqual(LiveCameraState.Starting, camera.State);
            camera.Stop();
            Assert.AreEqual(LiveCameraState.Stopped, camera.State);
            Assert.Throws<InvalidOperationException>(() => camera.Start());
            camera.Dispose();
            Assert.IsFalse(camera.GetStats(out _));
            Assert.IsFalse(camera.TryAcquireLatestFrame(out _));
            Assert.AreEqual(LiveCameraState.Stopped, camera.State);
            CollectionAssert.AreEqual(new[] { "start", "pause", "resume", "stop", "destroy" }, fake.Calls);
        }

        [Test]
        public void ARejectedStartCanBeRetried()
        {
            var fake = new FakeCamera { StartStatus = (int)Status.State };
            using var camera = new LiveCamera(fake);
            StringAssert.Contains("busy", Assert.Throws<InvalidOperationException>(() => camera.Start()).Message);
            fake.StartStatus = 0;
            Assert.AreEqual(Status.Ok, camera.StartAsync().GetAwaiter().GetResult());
            camera.StopAsync().GetAwaiter().GetResult();
            camera.Stop();
            CollectionAssert.AreEqual(new[] { "start", "start", "stop" }, fake.Calls);
        }

        [Test]
        public void StopWaitsForThePendingStart()
        {
            var fake = new FakeCamera { StartGate = new ManualResetEventSlim() };
            using var camera = new LiveCamera(fake);
            Task<Status> start = camera.StartAsync();
            Task stop;
            try
            {
                Assert.IsTrue(fake.StartEntered.Wait(3000));
                Assert.Throws<InvalidOperationException>(() => camera.StartAsync());
                stop = camera.StopAsync();
                Assert.IsFalse(stop.IsCompleted);
                Assert.AreSame(stop, camera.StopAsync());
            }
            finally
            {
                fake.StartGate.Set();
            }
            Assert.AreEqual(Status.Ok, start.GetAwaiter().GetResult());
            Assert.IsTrue(stop.Wait(3000));
            CollectionAssert.AreEqual(new[] { "start", "stop" }, fake.Calls);
        }

        [Test]
        public void FailedStartForgetsAPauseBeforeRetry()
        {
            var fake = new FakeCamera { StartGate = new ManualResetEventSlim(), StartStatus = (int)Status.State };
            using var camera = new LiveCamera(fake);
            Task<Status> start = camera.StartAsync();
            try
            {
                Assert.IsTrue(fake.StartEntered.Wait(3000));
                camera.Pause();
            }
            finally
            {
                fake.StartGate.Set();
            }
            Assert.Throws<InvalidOperationException>(() => start.GetAwaiter().GetResult());
            fake.StartStatus = 0;
            Assert.AreEqual(Status.Ok, camera.Start());
            Assert.AreEqual(LiveCameraState.Starting, camera.State);
            CollectionAssert.AreEqual(new[] { "start", "start" }, fake.Calls);
        }

        [Test]
        public void DisposeWaitsForStartWithPendingPause()
        {
            var fake = new FakeCamera { StartGate = new ManualResetEventSlim() };
            using var camera = new LiveCamera(fake);
            Task<Status> start = camera.StartAsync();
            Task dispose;
            try
            {
                Assert.IsTrue(fake.StartEntered.Wait(3000));
                camera.Pause();
                dispose = Task.Run(camera.Dispose);
                Assert.IsTrue(SpinWait.SpinUntil(() => !camera.GetStats(out _), 3000));
                Assert.IsFalse(dispose.IsCompleted);
                Assert.AreEqual(0, camera.Resume());
            }
            finally
            {
                fake.StartGate.Set();
            }
            Assert.IsTrue(Task.WaitAll(new Task[] { start, dispose }, 3000));
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Calls);
        }

        [Test]
        public void LifecycleCallbacksFinishBeforeStopOrDestroy()
        {
            foreach (bool resume in new[] { false, true })
            foreach (bool dispose in new[] { false, true })
            {
                var fake = new FakeCamera();
                using var camera = new LiveCamera(fake);
                camera.Start();
                if (resume) camera.Pause();
                using var closing = new ManualResetEventSlim();
                using var gate = new ManualResetEventSlim();
                fake.CallbackGate = gate;
                Task callback = Task.Run(() =>
                {
                    if (resume) camera.Resume();
                    else camera.Pause();
                });
                Task close;
                try
                {
                    Assert.IsTrue(fake.CallbackEntered.Wait(3000));
                    close = Task.Run(() =>
                    {
                        closing.Set();
                        if (dispose) camera.Dispose();
                        else camera.StopAsync().GetAwaiter().GetResult();
                    });
                    Assert.IsTrue(closing.Wait(3000));
                    Assert.IsFalse(close.IsCompleted);
                    Assert.AreEqual(0, fake.Destroys);
                }
                finally
                {
                    gate.Set();
                }
                Assert.IsTrue(Task.WaitAll(new[] { callback, close }, 3000));
                camera.Pause();
                Assert.AreEqual(0, camera.Resume());
                camera.Stop();
                camera.Dispose();
                CollectionAssert.AreEqual(resume
                    ? new[] { "start", "pause", "resume", "stop", "destroy" }
                    : new[] { "start", "pause", "stop", "destroy" }, fake.Calls);
            }
        }

        [Test]
        public void StateErrorsDoNotEscapePauseOrResume()
        {
            var fake = new FakeCamera { PauseStatus = (int)Status.State, AsleepNs = 123 };
            using var camera = new LiveCamera(fake);
            camera.Start();
            camera.Pause();
            Assert.AreEqual(0, camera.Resume());
            fake.PauseStatus = 0;
            fake.ResumeStatus = (int)Status.State;
            camera.Pause();
            Assert.AreEqual(0, camera.Resume());
            Assert.AreEqual(0, camera.Resume());
            CollectionAssert.AreEqual(new[] { "start", "pause", "pause", "resume" }, fake.Calls);
        }

        [Test]
        public void DisposeDestroysOnceEvenWhenStopFails()
        {
            var fake = new FakeCamera { StopStatus = (int)Status.Device };
            var camera = new LiveCamera(fake);
            camera.Start();
            Assert.Throws<InvalidOperationException>(camera.Stop);
            Assert.DoesNotThrow(camera.Dispose);
            Assert.DoesNotThrow(camera.Stop);
            camera.Dispose();
            camera.Pause();
            Assert.AreEqual(0, camera.Resume());
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Calls);
        }

        [Test]
        public void FourLeasesKeepPixelsAliveThroughStopAndDispose()
        {
            var fake = new FakeCamera();
            var camera = new LiveCamera(fake);
            camera.Start();
            fake.State = LiveCameraState.Running;
            var frames = new LiveFrame[4];
            for (int i = 0; i < frames.Length; ++i)
                Assert.IsTrue(camera.TryAcquireLatestFrame(out frames[i]));
            LiveFrame copy = frames[0];
            camera.Stop();
            Assert.IsFalse(camera.TryAcquireLatestFrame(out _));
            frames[0].Dispose();
            copy.Dispose();
            camera.Dispose();
            camera.Dispose();
            for (int i = 1; i < frames.Length; ++i)
            {
                Assert.AreEqual(0, fake.Destroys);
                Assert.AreEqual(i + 1, frames[i].Y[0]);
                frames[i].Dispose();
            }
            copy.Dispose();
            Assert.AreEqual(4, fake.Returned);
            Assert.AreEqual(1, fake.Destroys);
        }

        [Test]
        public void DisposeWaitsForAnAcquireInProgress()
        {
            var fake = new FakeCamera { AcquireGate = new ManualResetEventSlim() };
            using var camera = new LiveCamera(fake);
            camera.Start();
            fake.State = LiveCameraState.Running;
            LiveFrame held = default;
            Task<bool> acquire = Task.Run(() => camera.TryAcquireLatestFrame(out held));
            Task dispose;
            try
            {
                Assert.IsTrue(fake.AcquireEntered.Wait(3000));
                dispose = Task.Run(camera.Dispose);
                Assert.IsTrue(SpinWait.SpinUntil(() => !camera.GetStats(out _), 3000));
                Assert.IsFalse(dispose.IsCompleted);
            }
            finally
            {
                fake.AcquireGate.Set();
            }
            Assert.IsTrue(acquire.Result);
            Assert.IsTrue(dispose.Wait(3000));
            Assert.AreEqual(0, fake.Destroys);
            held.Dispose();
            Assert.AreEqual(1, fake.Destroys);
        }

        static void ReadFrame(LiveCamera camera)
        {
            if (camera.GetState(out bool attached) != LiveCameraState.Running || attached ||
                camera.State != LiveCameraState.Running || camera.IsRecordingAttached ||
                !camera.GetStats(out LiveFrameStats stats) || stats.FramesPublished != 1)
                Assert.Fail("state or stats");
            if (!camera.TryAcquireLatestFrame(out LiveFrame frame)) Assert.Fail("acquire");
            if (frame.Y[0] != 1) Assert.Fail("pixels");
            frame.Dispose();
        }

        [Test]
        public void FramesAndQueriesAllocateNothing()
        {
            var fake = new FakeCamera();
            using var camera = new LiveCamera(fake);
            camera.Start();
            fake.State = LiveCameraState.Running;
            for (int i = 0; i < 100; ++i) ReadFrame(camera);
            long before = GC.GetAllocatedBytesForCurrentThread();
            for (int i = 0; i < 1000; ++i) ReadFrame(camera);
            long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
            Assert.AreEqual(0L, allocated);
            Assert.AreEqual(1100, fake.Returned);
        }

        [Test]
        public void RecorderFrameOwnerAllocatesNothing()
        {
            var fake = new FakeSession { LiveFrames = true };
            using var recorder = new Recorder(fake);
            recorder.SetConsent(Consent.NotRequired, "test");
            recorder.Start("test.vrs");
            void Read()
            {
                if (!recorder.TryAcquireLatestFrame(out LiveFrame frame)) Assert.Fail("acquire");
                frame.Dispose();
            }
            for (int i = 0; i < 100; ++i) Read();
            long before = GC.GetAllocatedBytesForCurrentThread();
            for (int i = 0; i < 1000; ++i) Read();
            long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
            Assert.AreEqual(0L, allocated);
            Assert.AreEqual(0, fake.Held);
            Assert.AreEqual(0, fake.BadReleases);
        }

        static void Call(RecorderDriver driver, string method, params object[] args) =>
            typeof(RecorderDriver).GetMethod(method, BindingFlags.Instance | BindingFlags.NonPublic).Invoke(driver, args);

        [Test]
        public void DriverCanKeepAStoppedOrDisposedCamera()
        {
            var fake = new FakeCamera();
            using var camera = new LiveCamera(fake);
            camera.Start();
            camera.Pause();
            camera.Stop();
            var go = new GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.LiveCamera = camera;
                for (int i = 0; i < 2; ++i)
                {
                    Call(driver, "OnApplicationPause", true);
                    Call(driver, "OnApplicationPause", false);
                    Call(driver, "OnXrSessionStateChanged", 5, 6);
                    Call(driver, "OnXrSessionStateChanged", 2, 3);
                    Call(driver, "OnApplicationQuit");
                    camera.Dispose();
                }
                CollectionAssert.AreEqual(new[] { "start", "pause", "stop", "destroy" }, fake.Calls);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
            }
        }

        [Test]
        public void DriverPausesResumesAndStopsTheRecorderFirst()
        {
            var session = new FakeSession();
            using var recorder = new Recorder(session);
            recorder.SetConsent(Consent.NotRequired, "test");
            recorder.Start("test.vrs");
            var fake = new FakeCamera { Calls = session.Lifecycle, Prefix = "camera " };
            using var camera = new LiveCamera(fake);
            camera.Start();
            var go = new GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                driver.LiveCamera = camera;
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnXrSessionStateChanged", 5, 6);
                Call(driver, "OnApplicationPause", false);
                Assert.AreEqual(LiveCameraState.Paused, camera.State);
                Call(driver, "OnXrSessionStateChanged", 2, 3);
                Call(driver, "OnApplicationQuit");
                CollectionAssert.AreEqual(new[] { "start", "camera start", "pause", "camera pause",
                    "resume", "camera resume", "stop", "camera stop" }, session.Lifecycle);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
            }
        }

        [Test]
        public void CameraOnlyDriverResetsXrPauseOnSwapAndDisableWithoutKeepingAwake()
        {
            using var first = new LiveCamera(new FakeCamera());
            using var second = new LiveCamera(new FakeCamera());
            first.Start();
            int timeout = Screen.sleepTimeout;
            var go = new GameObject("driver");
            try
            {
                Screen.sleepTimeout = SleepTimeout.SystemSetting;
                var driver = go.AddComponent<RecorderDriver>();
                driver.LiveCamera = first;
                Call(driver, "Update");
                Call(driver, "OnXrSessionStateChanged", 5, 6);
                Call(driver, "OnApplicationPause", false);
                Assert.AreEqual(LiveCameraState.Paused, first.State);
                first.Stop();
                second.Start();
                driver.LiveCamera = second;
                Call(driver, "Update");
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnApplicationPause", false);
                Assert.AreEqual(LiveCameraState.Starting, second.State);
                Call(driver, "OnXrSessionStateChanged", 5, 6);
                Call(driver, "OnDisable");
                Call(driver, "OnXrSessionStateChanged", 2, 3);
                Assert.AreEqual(LiveCameraState.Paused, second.State);
                second.Resume();
                Assert.AreEqual(LiveCameraState.Starting, second.State);
                Assert.AreEqual(SleepTimeout.SystemSetting, Screen.sleepTimeout);
                Call(driver, "OnApplicationQuit");
                Assert.AreEqual(LiveCameraState.Stopped, second.State);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                Screen.sleepTimeout = timeout;
            }
        }

        sealed unsafe class FakeCamera : INativeLiveCamera
        {
            public List<string> Calls = new List<string>();
            public string Prefix = "";
            public LiveCameraState State;
            public bool Attached;
            public long AsleepNs;
            public int StartStatus, PauseStatus, ResumeStatus, StopStatus, Returned, Destroys;
            public readonly ManualResetEventSlim CallbackEntered = new ManualResetEventSlim();
            public ManualResetEventSlim CallbackGate;
            public readonly ManualResetEventSlim StartEntered = new ManualResetEventSlim();
            public readonly ManualResetEventSlim AcquireEntered = new ManualResetEventSlim();
            public ManualResetEventSlim StartGate, AcquireGate;
            readonly ulong[] held = new ulong[4];
            ulong next;
            byte* pixels;

            void Note(string name)
            {
                if (Volatile.Read(ref Destroys) != 0) throw new ObjectDisposedException(nameof(FakeCamera));
                lock (Calls) Calls.Add(Prefix + name);
            }

            public int Start()
            {
                StartEntered.Set();
                StartGate?.Wait();
                Note("start");
                if (StartStatus == 0) State = LiveCameraState.Starting;
                return StartStatus;
            }

            public int Stop()
            {
                Note("stop");
                State = LiveCameraState.Stopped;
                return StopStatus;
            }

            public int Pause()
            {
                WaitForCallback();
                Note("pause");
                if (PauseStatus == 0) State = LiveCameraState.Paused;
                return PauseStatus;
            }

            public int Resume(out long asleepNs)
            {
                WaitForCallback();
                Note("resume");
                if (ResumeStatus == 0) State = LiveCameraState.Starting;
                asleepNs = AsleepNs;
                return ResumeStatus;
            }

            void WaitForCallback()
            {
                if (CallbackGate == null) return;
                CallbackEntered.Set();
                CallbackGate.Wait();
            }

            public int GetState(out LiveCameraState state, out uint attached)
            {
                state = State;
                attached = Attached ? 1u : 0u;
                return 0;
            }

            public int GetStats(out LiveFrameStats stats)
            {
                stats = new LiveFrameStats { FramesPublished = 1 };
                return 0;
            }

            public int AcquireFrame(NativeLiveFrame* frame)
            {
                if (State != LiveCameraState.Running) return (int)Status.State;
                AcquireEntered.Set();
                AcquireGate?.Wait();
                if (pixels == null) pixels = (byte*)Marshal.AllocHGlobal(4 * 24);
                for (int i = 0; i < held.Length; ++i)
                {
                    if (held[i] != 0) continue;
                    held[i] = ++next;
                    *frame = default;
                    frame->Lease = next;
                    frame->Width = frame->Height = 4;
                    frame->Data = pixels + i * 24;
                    frame->Data[0] = (byte)(i + 1);
                    return 0;
                }
                return (int)Status.State;
            }

            public int ReleaseFrame(ulong lease)
            {
                if (Destroys != 0) throw new ObjectDisposedException(nameof(FakeCamera));
                for (int i = 0; i < held.Length; ++i)
                {
                    if (held[i] != lease) continue;
                    held[i] = 0;
                    ++Returned;
                    return 0;
                }
                return (int)Status.InvalidArg;
            }

            public string LastError() => "busy";

            public void Destroy()
            {
                Note("destroy");
                ++Destroys;
                if (pixels != null) Marshal.FreeHGlobal((IntPtr)pixels);
                pixels = null;
            }
        }
    }
}
