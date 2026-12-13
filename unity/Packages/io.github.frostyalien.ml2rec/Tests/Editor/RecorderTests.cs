using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Ml2Rec.Native;
using Newtonsoft.Json.Linq;
using NUnit.Framework;
using UnityEngine.TestTools;
using Unity.Collections.LowLevel.Unsafe;

namespace Ml2Rec.Tests
{
    // The recorder's lifecycle, with a stand-in for the native core.
    public sealed class RecorderTests
    {
        string root;

        [SetUp]
        public void SetUp()
        {
            root = Path.Combine(Path.GetTempPath(), "ml2rec_" + Guid.NewGuid());
            Directory.CreateDirectory(root);
        }

        static readonly Func<string, bool> IsGranted = Permissions.IsGranted;
        static readonly Action<string[], Action<string, bool>> Ask = Permissions.Ask;

        [TearDown]
        public void TearDown()
        {
            Permissions.IsGranted = IsGranted;
            Permissions.Ask = Ask;
            Directory.Delete(root, true);
        }

        static Recorder Started(FakeSession fake, string root)
        {
            var recorder = new Recorder(fake);
            recorder.SetConsent(Consent.NotRequired, "test");
            Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));
            return recorder;
        }

        static JObject Sidecar(string folder) => JObject.Parse(File.ReadAllText(Path.Combine(folder, "session.json")));

        [Test]
        public void StopTellsTheFolderTheRecordingIsComplete()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            Assert.IsTrue(recorder.IsRunning);
            recorder.Stop();
            Assert.AreEqual("complete", (string)Sidecar(recorder.FolderPath)["status"]);
            Assert.AreEqual("imu", (string)Sidecar(recorder.FolderPath)["recordings"][0]["streams"][0]["label"]);
            recorder.Dispose();
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public void StartSessionOnRunningRecorderPreservesActiveFolder()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            string active = recorder.FolderPath;
            Assert.Throws<InvalidOperationException>(() => recorder.StartSession(root, "second"));
            Assert.AreEqual(active, recorder.FolderPath);
            CollectionAssert.AreEqual(new[] { active }, Directory.GetDirectories(root));
            recorder.Stop();
            Assert.AreEqual("complete", (string)Sidecar(active)["status"]);
            recorder.Dispose();
        }

        [Test]
        public void TheLastFrameCostIsWhatTheNextFrameRecords()
        {
            var fake = new FakeSession { WriteFrameSleepMs = 20 };
            Recorder recorder = Started(fake, root);
            Assert.AreEqual(0, recorder.LastWriteFrameMs);
            recorder.WriteFrame();
            double cost = recorder.LastWriteFrameMs;
            Assert.GreaterOrEqual(cost, 20);
            Assert.Less(cost, 1000);
            fake.WriteFrameSleepMs = 0;
            recorder.WriteFrame();
            Assert.AreEqual((float)cost, fake.RecordedCaptureMs);
            Assert.Less(recorder.LastWriteFrameMs, cost);
            recorder.Dispose();
        }

        [Test]
        public void TheDriverStopsWhenTheAppQuits()
        {
            Recorder recorder = Started(new FakeSession(), root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                typeof(RecorderDriver).GetMethod("OnApplicationQuit", BindingFlags.Instance | BindingFlags.NonPublic).Invoke(driver, null);
                Assert.IsFalse(recorder.IsRunning);
                Assert.AreEqual("complete", (string)Sidecar(recorder.FolderPath)["status"]);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
            }
        }

        [Test]
        public void TheDriverKeepsTheHeadsetAwakeWhileItRecords()
        {
            int before = UnityEngine.Screen.sleepTimeout;
            Recorder recorder = Started(new FakeSession(), root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                UnityEngine.Screen.sleepTimeout = UnityEngine.SleepTimeout.SystemSetting;
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                Call(driver, "Update");
                Assert.AreEqual(UnityEngine.SleepTimeout.NeverSleep, UnityEngine.Screen.sleepTimeout);
                recorder.Stop();
                Call(driver, "Update");
                Assert.AreEqual(UnityEngine.SleepTimeout.SystemSetting, UnityEngine.Screen.sleepTimeout);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                UnityEngine.Screen.sleepTimeout = before;
                recorder.Dispose();
            }
        }

        static void Call(RecorderDriver driver, string method, params object[] args) =>
            typeof(RecorderDriver).GetMethod(method, BindingFlags.Instance | BindingFlags.NonPublic).Invoke(driver, args);

        static void SetField(RecorderDriver driver, string field, object value) =>
            typeof(RecorderDriver).GetField(field, BindingFlags.Instance | BindingFlags.NonPublic).SetValue(driver, value);

        [Test]
        public void APauseWithoutASleepIsAGapInTheSameFile()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                int ended = 0;
                driver.EndedBySleep += _ => ++ended;
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnApplicationPause", false);
                Call(driver, "Update");
                Assert.IsTrue(recorder.IsRunning);
                Assert.AreEqual(0, ended);
                CollectionAssert.AreEqual(new[] { "start", "pause", "resume" }, fake.Lifecycle);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [Test]
        public void OpenXrSessionStateTransitionsAreIdempotentWithAppPause()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                // Focused while not paused does not emit a spurious resume.
                Call(driver, "OnXrSessionStateChanged", 4, 5);
                // Stopping pauses; a subsequent OnApplicationPause(true) is a no-op.
                Call(driver, "OnXrSessionStateChanged", 5, 6);
                Call(driver, "OnApplicationPause", true);
                // Focused resumes once; a subsequent OnApplicationPause(false) is a no-op.
                Call(driver, "OnXrSessionStateChanged", 4, 5);
                Call(driver, "OnApplicationPause", false);
                Assert.IsTrue(recorder.IsRunning);
                CollectionAssert.AreEqual(new[] { "start", "pause", "resume" }, fake.Lifecycle);
                CollectionAssert.AreEqual(new[] { "xr_session_state", "xr_session_state", "xr_session_state" }, fake.States);
                Assert.AreEqual("{\"state\": \"stopping\", \"before\": \"focused\"}", fake.StatePayloads[1]);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [TestCase(3)]  // synchronized
        [TestCase(4)]  // visible
        [TestCase(5)]  // focused
        public void APauseThatOpenXrBeganEndsAtTheFirstStateThatRuns(int runningState)
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                Call(driver, "OnXrSessionStateChanged", 5, 6);  // stopping
                Call(driver, "OnXrSessionStateChanged", 6, 1);  // idle
                Call(driver, "OnXrSessionStateChanged", 1, 2);  // ready
                CollectionAssert.AreEqual(new[] { "start", "pause" }, fake.Lifecycle);
                Call(driver, "OnXrSessionStateChanged", 2, runningState);
                CollectionAssert.AreEqual(new[] { "start", "pause", "resume" }, fake.Lifecycle);
                Assert.AreEqual(4, fake.States.Count);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [Test]
        public void AppPauseAndOpenXrPauseMustBothEndBeforeResume()
        {
            // Order 1: OpenXR reaches synchronized/visible while Android is still paused.
            var fake1 = new FakeSession();
            Recorder rec1 = Started(fake1, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = rec1;
                Call(driver, "OnXrSessionStateChanged", 5, 6);  // stopping
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnXrSessionStateChanged", 2, 3);  // synchronized while appPaused is still true
                Call(driver, "OnXrSessionStateChanged", 3, 4);  // visible while appPaused is still true
                CollectionAssert.AreEqual(new[] { "start", "pause" }, fake1.Lifecycle);
                Call(driver, "OnApplicationPause", false);
                CollectionAssert.AreEqual(new[] { "start", "pause", "resume" }, fake1.Lifecycle);

                // Order 2: Android resumes while OpenXR is still stopped/ready.
                var fake2 = new FakeSession();
                Recorder rec2 = Started(fake2, root);
                try
                {
                    driver.Recorder = rec2;
                    Call(driver, "Update");
                    Call(driver, "OnXrSessionStateChanged", 5, 6);  // stopping
                    Call(driver, "OnApplicationPause", true);
                    Call(driver, "OnApplicationPause", false);
                    Call(driver, "OnXrSessionStateChanged", 1, 2);  // ready: still xrPaused
                    CollectionAssert.AreEqual(new[] { "start", "pause" }, fake2.Lifecycle);
                    Call(driver, "OnXrSessionStateChanged", 2, 3);  // synchronized
                    CollectionAssert.AreEqual(new[] { "start", "pause", "resume" }, fake2.Lifecycle);
                }
                finally
                {
                    rec2.Dispose();
                }
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                rec1.Dispose();
            }
        }

        [Test]
        public void SwappingRecorderClearsPriorOpenXrPause()
        {
            var fake1 = new FakeSession();
            var fake2 = new FakeSession();
            Recorder rec1 = Started(fake1, root);
            Recorder rec2 = Started(fake2, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = rec1;
                Call(driver, "Update");
                Call(driver, "OnXrSessionStateChanged", 5, 6);  // stopping on rec1
                driver.Recorder = rec2;
                Call(driver, "Update");
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnApplicationPause", false);
                CollectionAssert.AreEqual(new[] { "start", "pause", "resume" }, fake2.Lifecycle);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                rec1.Dispose();
                rec2.Dispose();
            }
        }

        [Test]
        public void AnOverlayDoesNotEndTheAppsOwnPause()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnXrSessionStateChanged", 5, 4);  // focused to visible: still paused
                CollectionAssert.AreEqual(new[] { "start", "pause" }, fake.Lifecycle);
                Call(driver, "OnApplicationPause", false);
                CollectionAssert.AreEqual(new[] { "start", "pause", "resume" }, fake.Lifecycle);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [Test]
        public void ASleepEndsTheRecordingAndSaysSo()
        {
            var fake = new FakeSession { AsleepNs = 61_250_000_000 };
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                var ends = new List<SleepEnd>();
                driver.EndedBySleep += ends.Add;
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnApplicationPause", false);
                Assert.IsFalse(recorder.IsRunning);
                Assert.IsTrue(recorder.Stopping.Wait(5000));
                Call(driver, "Update");
                Call(driver, "Update");
                Assert.AreEqual(1, ends.Count);
                Assert.AreEqual(61.25, ends[0].AsleepS, 1e-9);
                Assert.IsTrue(ends[0].Closed);
                Assert.IsFalse(ends[0].Resumed);
                JObject info = Sidecar(recorder.FolderPath);
                Assert.AreEqual("ended_by_sleep", (string)info["status"]);
                Assert.AreEqual(61.25, (double)info["recordings"][0]["asleep_s"], 1e-9);
                CollectionAssert.AreEqual(new[] { "start", "pause", "resume", "stop_after_sleep" }, fake.Lifecycle);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
            CollectionAssert.AreEqual(new[] { "start", "pause", "resume", "stop_after_sleep", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public void AHotHeadsetIsToldOncePerStatusAndTheRecordingGoesOn()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                var alerts = new List<int>();
                driver.ThermalAlert += alerts.Add;
                // Each status is read on a check of its own: the driver checks once a second.
                foreach (int status in new[] { 1, 2, 2, 5, 1, 3 })
                {
                    fake.LastRead = new DeviceStatus { ThermalStatus = status };
                    Call(driver, "Update");
                    SetField(driver, "nextCheck", 0.0);
                }
                CollectionAssert.AreEqual(new[] { 2, 5, 3 }, alerts);
                Assert.IsTrue(recorder.IsRunning);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [Test]
        public void RunningOutOfStorageEndsTheRecordingAndSaysSo()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                var faults = new List<FaultEnd>();
                driver.Faulted += faults.Add;
                Call(driver, "Update");
                Assert.IsTrue(recorder.IsRunning);
                fake.WriteFrameStatus = (int)Status.NoSpace;
                UnityEngine.TestTools.LogAssert.Expect(UnityEngine.LogType.Warning, "ml2rec: free storage ran out; the recording ends");
                Call(driver, "Update");
                Assert.IsFalse(recorder.IsRunning);
                Assert.IsFalse(recorder.FileFailed);
                Assert.IsTrue(recorder.Stopping.Wait(5000));
                Call(driver, "Update");
                Call(driver, "Update");
                Assert.AreEqual(1, faults.Count);
                Assert.AreEqual("storage_low", faults[0].Reason);
                Assert.IsTrue(faults[0].Closed);
                JObject info = Sidecar(recorder.FolderPath);
                Assert.AreEqual("ended_by_fault", (string)info["status"]);
                Assert.AreEqual("storage_low", (string)info["recordings"][0]["fault"]);
                // The app's own stop afterwards is the same stop.
                Assert.DoesNotThrow(() => recorder.Stop());
                CollectionAssert.AreEqual(new[] { "start", "stop" }, fake.Lifecycle);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Lifecycle);
        }

        // A recorder of two files, the second after a sleep, whose sessions are first and second.
        Recorder SleptAndWentOn(FakeSession first, FakeSession second, RecorderDriver driver, List<SleepEnd> ends)
        {
            var recorder = new Recorder(first, () => second);
            recorder.SetConsent(Consent.Obtained, "p");
            recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).Enable(Streams.EyeGaze).ResumeAfterSleep().Resolve());
            Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));
            // Revoked while asleep: the next file skips it.
            Permissions.IsGranted = p => p != Permissions.EyeTracking;
            driver.Recorder = recorder;
            driver.EndedBySleep += ends.Add;
            Call(driver, "OnApplicationPause", true);
            Call(driver, "OnApplicationPause", false);
            Assert.IsTrue(recorder.Stopping.Wait(5000));
            Call(driver, "Update");
            return recorder;
        }

        [Test]
        public void WithResumeAfterSleepASleepGoesOnInTheNextFile()
        {
            var first = new FakeSession { AsleepNs = 61_250_000_000 };
            var second = new FakeSession();
            var go = new UnityEngine.GameObject("driver");
            Recorder recorder = null;
            try
            {
                var ends = new List<SleepEnd>();
                recorder = SleptAndWentOn(first, second, go.AddComponent<RecorderDriver>(), ends);
                Assert.IsTrue(recorder.IsRunning);
                Assert.AreEqual(1, ends.Count);
                Assert.IsTrue(ends[0].Resumed);
                Assert.AreEqual(Path.Combine(recorder.FolderPath, "recording_2.vrs"), second.Path);
                Assert.AreEqual(first.Config, second.Config);
                Assert.AreEqual("recording.vrs", second.Tags["continues_file"]);
                CollectionAssert.IsEmpty(first.Skips);
                CollectionAssert.AreEqual(new[] { "eye_gaze com.magicleap.permission.EYE_TRACKING" }, second.Skips);
                foreach (string tag in new[] { "consent", "protocol_id", "app_id", "requested_config_json" })
                    Assert.AreEqual(first.Tags[tag], second.Tags[tag], tag);
                Assert.IsFalse(first.Tags.ContainsKey("continues_file"));
                JObject info = Sidecar(recorder.FolderPath);
                Assert.AreEqual("recording", (string)info["status"]);
                Assert.AreEqual("ended_by_sleep", (string)info["recordings"][0]["status"]);
                Assert.AreEqual("recording.vrs", (string)info["recordings"][1]["continues"]);
                recorder.Stop();
                Assert.AreEqual("complete", (string)Sidecar(recorder.FolderPath)["status"]);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder?.Dispose();
            }
            CollectionAssert.AreEqual(new[] { "start", "pause", "resume", "stop_after_sleep", "destroy" }, first.Lifecycle);
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, second.Lifecycle);
        }

        // If Android cannot say which permissions the app holds on waking, the recording ends there, and the sleep's
        // file still closes.
        [Test]
        public void ASleepWhosePermissionsCannotBeReadEndsTheRecording()
        {
            var first = new FakeSession { AsleepNs = 61_250_000_000 };
            var second = new FakeSession();
            var go = new UnityEngine.GameObject("driver");
            var recorder = new Recorder(first, () => second);
            try
            {
                recorder.SetConsent(Consent.Obtained, "p");
                recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).Enable(Streams.EyeGaze).ResumeAfterSleep().Resolve());
                Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));
                Permissions.IsGranted = p => throw new InvalidOperationException("no activity");
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                var ends = new List<SleepEnd>();
                driver.EndedBySleep += ends.Add;
                LogAssert.Expect(UnityEngine.LogType.Warning, new System.Text.RegularExpressions.Regex("permissions could not be read: no activity"));
                Call(driver, "OnApplicationPause", true);
                Call(driver, "OnApplicationPause", false);
                Assert.IsTrue(recorder.Stopping.Wait(5000));
                Call(driver, "Update");
                Assert.IsFalse(recorder.IsRunning);
                Assert.AreEqual(1, ends.Count);
                Assert.IsFalse(ends[0].Resumed);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
            CollectionAssert.Contains(first.Lifecycle, "stop_after_sleep");
            CollectionAssert.IsEmpty(second.Lifecycle);
        }

        [Test]
        public void WithoutResumeAfterSleepASleepEndsTheRecording()
        {
            var first = new FakeSession { AsleepNs = 1_000_000_000 };
            var second = new FakeSession();
            var recorder = new Recorder(first, () => second);
            recorder.SetConsent(Consent.Obtained, "p");
            recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).Resolve());
            recorder.StartSession(root, "x");
            recorder.Pause();
            recorder.Resume();
            Assert.IsTrue(recorder.Stopping.Wait(5000));
            Assert.IsFalse(recorder.IsRunning);
            Assert.IsTrue(recorder.TakeSleepEnd(out SleepEnd end));
            Assert.IsFalse(end.Resumed);
            CollectionAssert.IsEmpty(second.Lifecycle);
            recorder.Dispose();
        }

        // A recorder with ResumeAfterSleep, woken from a sleep, whose file is still closing: the first session's SleepGate holds it.
        Recorder InTheHandOver(FakeSession first, FakeSession second)
        {
            first.AsleepNs = 1_000_000_000;
            first.SleepGate = new ManualResetEventSlim();
            var recorder = new Recorder(first, () => second);
            recorder.SetConsent(Consent.Obtained, "p");
            recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).ResumeAfterSleep().Resolve());
            Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));
            recorder.Pause();
            recorder.Resume();
            return recorder;
        }

        static void SetLater(ManualResetEventSlim gate) => Task.Delay(100).ContinueWith(_ => gate.Set());

        [Test]
        public void AStopWhileTheSleepsFileClosesEndsTheRecording()
        {
            var first = new FakeSession();
            var second = new FakeSession();
            Recorder recorder = InTheHandOver(first, second);
            Task stop = recorder.StopAsync();
            first.SleepGate.Set();
            Assert.IsTrue(stop.Wait(5000));
            Assert.IsFalse(recorder.IsRunning);
            CollectionAssert.IsEmpty(second.Lifecycle);
            Assert.IsTrue(recorder.TakeSleepEnd(out SleepEnd end));
            Assert.IsFalse(end.Resumed);
            Assert.AreEqual("ended_by_sleep", (string)Sidecar(recorder.FolderPath)["status"]);
            recorder.Dispose();
        }

        [Test]
        public void AStopWhileTheNextFileStartsStopsIt()
        {
            var first = new FakeSession();
            var second = new FakeSession { StartGate = new ManualResetEventSlim() };
            Recorder recorder = InTheHandOver(first, second);
            first.SleepGate.Set();
            Assert.IsTrue(second.StartEntered.Wait(5000));
            Task stop = recorder.StopAsync();
            second.StartGate.Set();
            Assert.IsTrue(stop.Wait(5000));
            Assert.IsFalse(recorder.IsRunning);
            CollectionAssert.AreEqual(new[] { "start", "stop" }, second.Lifecycle);
            Assert.IsTrue(recorder.TakeSleepEnd(out SleepEnd end));
            Assert.IsFalse(end.Resumed);
            JObject info = Sidecar(recorder.FolderPath);
            Assert.AreEqual("complete", (string)info["status"]);
            Assert.AreEqual("complete", (string)info["recordings"][1]["status"]);
            recorder.Dispose();
        }

        [Test]
        public void QuitWhileTheSleepsFileClosesEndsTheRecording()
        {
            var first = new FakeSession();
            var second = new FakeSession();
            Recorder recorder = InTheHandOver(first, second);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                SetLater(first.SleepGate);
                Call(driver, "OnApplicationQuit");
                Assert.IsTrue(recorder.Stopping.IsCompleted);
                Assert.IsFalse(recorder.IsRunning);
                CollectionAssert.IsEmpty(second.Lifecycle);
                Assert.AreNotEqual("recording", (string)Sidecar(recorder.FolderPath)["status"]);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [Test]
        public void DisposeWhileTheSleepsFileClosesEndsTheRecording()
        {
            var first = new FakeSession();
            var second = new FakeSession();
            Recorder recorder = InTheHandOver(first, second);
            SetLater(first.SleepGate);
            recorder.Dispose();
            Assert.IsFalse(recorder.IsRunning);
            CollectionAssert.IsEmpty(second.Lifecycle);
            Assert.AreNotEqual("recording", (string)Sidecar(recorder.FolderPath)["status"]);
            Assert.IsTrue(first.Destroyed);
        }

        [Test]
        public void DiscardWhileTheNextFileStartsDeletesItAll()
        {
            var first = new FakeSession();
            var second = new FakeSession { StartGate = new ManualResetEventSlim() };
            Recorder recorder = InTheHandOver(first, second);
            first.SleepGate.Set();
            Assert.IsTrue(second.StartEntered.Wait(5000));
            Task discard = recorder.DiscardAsync();
            second.StartGate.Set();
            Assert.IsTrue(discard.Wait(5000));
            Assert.IsFalse(recorder.IsRunning);
            Assert.IsFalse(Directory.Exists(recorder.FolderPath));
            CollectionAssert.AreEqual(new[] { "start", "stop", "discard" }, second.Lifecycle);
            CollectionAssert.Contains(first.Lifecycle, "discard");
            recorder.Dispose();
        }

        [Test]
        public void TheDriverComparesANewRecordersStreamsWithNothing()
        {
            var go = new UnityEngine.GameObject("driver");
            Recorder first = Started(new FakeSession { State = StreamState.Running }, root);
            Recorder second = Started(new FakeSession { State = StreamState.Running }, root);
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                var changes = new List<string>();
                driver.StreamChanged += (label, before, now) => changes.Add($"{label} {before} {now}");
                driver.Recorder = first;
                Call(driver, "Update");
                driver.Recorder = second;
                Call(driver, "Update");
                CollectionAssert.AreEqual(new[] { "imu Idle Running", "imu Idle Running" }, changes);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                first.Dispose();
                second.Dispose();
            }
        }

        [Test]
        public void ASpanBegunBeforeASleepCannotEndOneOfTheNextFile()
        {
            var first = new FakeSession { AsleepNs = 1_000_000_000 };
            var second = new FakeSession();
            var recorder = new Recorder(first, () => second);
            recorder.SetConsent(Consent.Obtained, "p");
            recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).ResumeAfterSleep().Resolve());
            recorder.StartSession(root, "x");
            long before = recorder.BeginSpan("trial");
            recorder.Pause();
            recorder.Resume();
            Assert.IsTrue(recorder.Stopping.Wait(5000));
            Assert.IsTrue(recorder.IsRunning);
            long after = recorder.BeginSpan("trial");  // the same id in its own file
            Assert.AreNotEqual(before, after);
            Assert.Throws<ArgumentException>(() => recorder.EndSpan(before));
            Assert.AreEqual(0, second.EndedSpans);
            Assert.IsTrue(recorder.EndSpan(after));
            Assert.AreEqual(1, second.EndedSpans);
            recorder.Dispose();
        }

        [Test]
        public void ALiveFrameGoesBackToTheFileItCameFrom()
        {
            var first = new FakeSession { AsleepNs = 1_000_000_000, LiveFrames = true };
            var second = new FakeSession { LiveFrames = true };
            var recorder = new Recorder(first, () => second);
            recorder.SetConsent(Consent.Obtained, "p");
            recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).ResumeAfterSleep().Resolve());
            recorder.StartSession(root, "x");
            Assert.IsTrue(recorder.TryAcquireLatestFrame(out LiveFrame frame));
            recorder.Pause();
            recorder.Resume();
            Assert.IsTrue(recorder.Stopping.Wait(5000));
            Assert.IsTrue(recorder.IsRunning);
            recorder.Dispose();
            Assert.IsFalse(first.Destroyed);
            frame.Dispose();
            Assert.AreEqual(0, first.Held);
            Assert.AreEqual(0, first.BadReleases + second.BadReleases);
            Assert.IsTrue(first.Destroyed && second.Destroyed);
        }

        [Test]
        public void DiscardAfterStopDeletesTheRecording()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            recorder.StopAsync().Wait();
            recorder.DiscardAsync().Wait();
            Assert.IsFalse(Directory.Exists(recorder.FolderPath));
            CollectionAssert.AreEqual(new[] { "start", "stop", "discard" }, fake.Lifecycle);
        }

        [Test]
        public void DiscardWaitsForAStopUnderWay()
        {
            var fake = new FakeSession { StopGate = new ManualResetEventSlim() };
            Recorder recorder = Started(fake, root);
            Task stop = recorder.StopAsync();
            Task discard = recorder.DiscardAsync();
            Assert.IsFalse(discard.Wait(100));
            fake.StopGate.Set();
            Assert.IsTrue(discard.Wait(5000));
            Assert.IsTrue(stop.IsCompleted);
            Assert.IsFalse(Directory.Exists(recorder.FolderPath));
            CollectionAssert.AreEqual(new[] { "start", "stop", "discard" }, fake.Lifecycle);
        }

        [Test]
        public void EndingSpanZeroSaysNo()
        {
            Recorder recorder = Started(new FakeSession(), root);
            Assert.IsFalse(recorder.EndSpan(0));
            Assert.IsTrue(recorder.EndSpan(recorder.BeginSpan("x")));
            Assert.Throws<ArgumentException>(() => recorder.EndSpan(7));
            recorder.Dispose();
        }

        [Test]
        public void DisposeDoesNotTellAFailedStopAgain()
        {
            var fake = new FakeSession { StopStatus = (int)Status.IO };
            Recorder recorder = Started(fake, root);
            Assert.Throws<InvalidOperationException>(() => recorder.Stop());
            Assert.AreEqual("failed", (string)Sidecar(recorder.FolderPath)["status"]);
            Assert.DoesNotThrow(() => recorder.Dispose());
            Assert.IsTrue(fake.Destroyed);
        }

        [Test]
        public void DisposeTellsTheFailureOfTheStopItMakes()
        {
            var fake = new FakeSession { StopStatus = (int)Status.IO };
            Recorder recorder = Started(fake, root);
            Assert.Throws<InvalidOperationException>(() => recorder.Dispose());
            Assert.IsTrue(fake.Destroyed);
        }

        [TestCase((int)Status.Ok, "complete")]
        [TestCase((int)Status.IO, "failed")]
        public void AStopPastTheCloseBoundSaysClosingThenTheRealEnd(int closed, string said)
        {
            var fake = new FakeSession { StopStatus = (int)Status.Closing, CloseGate = new ManualResetEventSlim(), ClosedStatus = closed };
            Recorder recorder = Started(fake, root);
            Task stop = recorder.StopAsync();
            Assert.IsTrue(fake.WaitClosedEntered.Wait(5000));
            Assert.AreEqual("closing", (string)Sidecar(recorder.FolderPath)["status"]);
            Assert.IsFalse(stop.Wait(100));
            fake.CloseGate.Set();
            if (closed == (int)Status.Ok) Assert.IsTrue(stop.Wait(5000));
            else Assert.Throws<AggregateException>(() => stop.Wait(5000));
            Assert.AreEqual(said, (string)Sidecar(recorder.FolderPath)["status"]);
            recorder.Dispose();
            CollectionAssert.AreEqual(new[] { "start", "stop", "wait_closed", "destroy" }, fake.Lifecycle);
        }

        [TestCase(true)]
        [TestCase(false)]
        public void DisposeDoesNotWaitForAFileStillClosing(bool stoppedBefore)
        {
            var fake = new FakeSession { StopStatus = (int)Status.Closing, CloseGate = new ManualResetEventSlim() };
            Recorder recorder = Started(fake, root);
            if (stoppedBefore)
            {
                recorder.StopAsync();
                Assert.IsTrue(fake.WaitClosedEntered.Wait(5000));
            }
            Task dispose = Task.Run(() => recorder.Dispose());
            Assert.IsTrue(dispose.Wait(5000));
            Assert.IsNull(dispose.Exception);
            Assert.IsTrue(fake.WaitClosedEntered.Wait(5000));
            Assert.IsFalse(fake.Destroyed);
            Assert.AreEqual("closing", (string)Sidecar(recorder.FolderPath)["status"]);
            // The stop's task frees the session once the file is closed.
            fake.CloseGate.Set();
            Assert.IsTrue(recorder.Stopping.Wait(5000));
            Assert.IsTrue(fake.Destroyed);
            Assert.AreEqual("complete", (string)Sidecar(recorder.FolderPath)["status"]);
        }

        [Test]
        public void TheStopAtQuitLeavesAFileStillClosingAtClosing()
        {
            var fake = new FakeSession { StopStatus = (int)Status.Closing, CloseGate = new ManualResetEventSlim() };
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                Task quit = Task.Run(() => Call(driver, "OnApplicationQuit"));
                Assert.IsTrue(quit.Wait(5000));
                Assert.IsNull(quit.Exception);
                Assert.IsTrue(fake.WaitClosedEntered.Wait(5000));
                Assert.AreEqual("closing", (string)Sidecar(recorder.FolderPath)["status"]);
                Assert.IsFalse(recorder.Stopping.IsCompleted);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                fake.CloseGate.Set();
                Assert.IsTrue(recorder.Stopping.Wait(5000));  // it writes session.json until then
                recorder.Dispose();
            }
            Assert.AreEqual("complete", (string)Sidecar(recorder.FolderPath)["status"]);
        }

        [Test]
        public void AFailingSidecarWriteStillWaitsForCloseAndPublishesFaultAndSleepEnds()
        {
            // Closing past bound with an unwritable sidecar still calls WaitClosed and keeps Dispose bounded.
            var closingFake = new FakeSession { StopStatus = (int)Status.Closing, CloseGate = new ManualResetEventSlim() };
            Recorder closingRec = Started(closingFake, root);
            Directory.CreateDirectory(Path.Combine(closingRec.FolderPath, "session.json.new"));
            UnityEngine.TestTools.LogAssert.ignoreFailingMessages = true;
            try
            {
                Task stop = closingRec.StopAsync();
                Task dispose = Task.Run(() => closingRec.Dispose());
                Assert.IsTrue(dispose.Wait(5000));
                Assert.IsTrue(closingFake.WaitClosedEntered.Wait(5000));
                Assert.IsFalse(closingFake.Destroyed);
                closingFake.CloseGate.Set();
                Assert.IsTrue(stop.Wait(5000));
                Assert.IsTrue(closingFake.Destroyed);
                CollectionAssert.AreEqual(new[] { "start", "stop", "wait_closed", "destroy" }, closingFake.Lifecycle);

                // Storage fault with an unwritable sidecar still publishes Faulted.
                var faultFake = new FakeSession { WriteFrameStatus = (int)Status.NoSpace };
                Recorder faultRec = Started(faultFake, root);
                Directory.CreateDirectory(Path.Combine(faultRec.FolderPath, "session.json.new"));
                faultRec.WriteFrame();
                Assert.IsTrue(faultRec.Stopping.Wait(5000));
                Assert.IsTrue(faultRec.TakeFaultEnd(out FaultEnd fault));
                Assert.AreEqual("storage_low", fault.Reason);
                Assert.IsTrue(fault.Closed);
                faultRec.Dispose();

                // Sleep end with an unwritable sidecar still publishes EndedBySleep.
                var sleepFake = new FakeSession { AsleepNs = 5_000_000_000 };
                Recorder sleepRec = Started(sleepFake, root);
                Directory.CreateDirectory(Path.Combine(sleepRec.FolderPath, "session.json.new"));
                sleepRec.Pause();
                sleepRec.Resume();
                Assert.IsTrue(sleepRec.Stopping.Wait(5000));
                Assert.IsTrue(sleepRec.TakeSleepEnd(out SleepEnd slept));
                Assert.AreEqual(5.0, slept.AsleepS, 1e-9);
                Assert.IsTrue(slept.Closed);
                sleepRec.Dispose();
            }
            finally
            {
                UnityEngine.TestTools.LogAssert.ignoreFailingMessages = false;
            }
        }

        [TestCase(false)]
        [TestCase(true)]
        public void DisposeDoesNotWaitForADiscardStillClosing(bool stopFirst)
        {
            var fake = new FakeSession { StopStatus = (int)Status.Closing, CloseGate = new ManualResetEventSlim() };
            Recorder recorder = Started(fake, root);
            if (stopFirst)
            {
                recorder.StopAsync();
                Assert.IsTrue(fake.WaitClosedEntered.Wait(5000));
            }
            Task discard = recorder.DiscardAsync();
            Task dispose = Task.Run(() => recorder.Dispose());
            Assert.IsTrue(dispose.Wait(5000));
            Assert.IsNull(dispose.Exception);
            Assert.IsTrue(fake.WaitClosedEntered.Wait(5000));
            Assert.IsFalse(fake.Destroyed);
            Assert.IsFalse(discard.IsCompleted);
            fake.CloseGate.Set();
            Assert.IsTrue(discard.Wait(5000));
            Assert.IsTrue(fake.Destroyed);
            Assert.IsFalse(Directory.Exists(recorder.FolderPath));
            CollectionAssert.AreEqual(new[] { "start", "stop", "wait_closed", "discard", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public void DiscardDuringStartWaitsForAnEarlierStopAsync()
        {
            var fake = new FakeSession { StartGate = new ManualResetEventSlim(), StopGate = new ManualResetEventSlim() };
            var recorder = new Recorder(fake);
            recorder.SetConsent(Consent.NotRequired, "test");
            recorder.Configure(new RecordingConfig());
            Task<Status> starting = recorder.StartSessionAsync(root, "race");
            Assert.IsTrue(fake.StartEntered.Wait(2000));
            Task stop = recorder.StopAsync();
            Task discard = recorder.DiscardAsync();
            fake.StartGate.Set();
            Assert.IsTrue(starting.Wait(5000));
            Assert.IsFalse(discard.Wait(100));
            fake.StopGate.Set();
            Assert.IsTrue(stop.Wait(5000));
            Assert.IsTrue(discard.Wait(5000));
            Assert.IsFalse(Directory.Exists(recorder.FolderPath));
            CollectionAssert.AreEqual(new[] { "start", "stop", "discard" }, fake.Lifecycle);
            recorder.Dispose();
        }

        [Test]
        public void DiscardAfterStartCompletesDoesNotStealStartedNativeFromPendingStop()
        {
            var fake = new FakeSession
            {
                StartGate = new ManualResetEventSlim(),
                StopStatus = (int)Status.Closing,
                CloseGate = new ManualResetEventSlim(),
            };
            var recorder = new Recorder(fake);
            recorder.SetConsent(Consent.NotRequired, "test");
            recorder.Configure(new RecordingConfig());
            Task<Status> starting = recorder.StartSessionAsync(root, "race_closing");
            Assert.IsTrue(fake.StartEntered.Wait(2000));

            // Hold StopAsync's background task right before it reads startedNative while StartNative finishes.
            var holdStop = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            typeof(Recorder).GetField("startTask", BindingFlags.Instance | BindingFlags.NonPublic).SetValue(recorder, holdStop.Task);
            Task stop = recorder.StopAsync();

            fake.StartGate.Set();
            Assert.IsTrue(starting.Wait(5000));
            Task discard = recorder.DiscardAsync();
            UnityEngine.TestTools.LogAssert.Expect(UnityEngine.LogType.Warning,
                "ml2rec: the file is still closing after 10 s; the stop waits for it");
            holdStop.SetResult(true);

            Task dispose = Task.Run(() => recorder.Dispose());
            Assert.IsTrue(dispose.Wait(5000));
            Assert.IsNull(dispose.Exception);
            Assert.IsTrue(fake.WaitClosedEntered.Wait(5000));
            Assert.IsFalse(fake.Destroyed);
            Assert.IsFalse(discard.IsCompleted);

            fake.CloseGate.Set();
            Assert.IsTrue(stop.Wait(5000));
            Assert.IsTrue(discard.Wait(5000));
            Assert.IsTrue(fake.Destroyed);
            Assert.IsFalse(Directory.Exists(recorder.FolderPath));
            CollectionAssert.AreEqual(new[] { "start", "stop", "wait_closed", "discard", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public void DisposeWaitsForACallUnderWay()
        {
            var fake = new FakeSession { MarkGate = new ManualResetEventSlim() };
            Recorder recorder = Started(fake, root);
            Task<bool> mark = Task.Run(() => recorder.Mark("x"));
            Assert.IsTrue(fake.MarkEntered.Wait(5000));
            Task dispose = Task.Run(() => recorder.Dispose());
            Assert.IsFalse(dispose.Wait(200));
            Assert.IsFalse(fake.Destroyed);
            fake.MarkGate.Set();
            Assert.IsTrue(mark.Result);
            Assert.IsTrue(dispose.Wait(5000));
            Assert.IsTrue(fake.Destroyed);
        }

        [Test]
        public void DisposeWaitsForWriteFrameUnderWay()
        {
            var fake = new FakeSession { WriteFrameGate = new ManualResetEventSlim() };
            Recorder recorder = Started(fake, root);
            Task dispose = null;
            bool disposeBlockedWhileWriting = false;
            bool destroyedWhileWriting = false;
            Task bg = Task.Run(() =>
            {
                Assert.IsTrue(fake.WriteFrameEntered.Wait(5000));
                dispose = Task.Run(() => recorder.Dispose());
                disposeBlockedWhileWriting = !dispose.Wait(200);
                destroyedWhileWriting = fake.Destroyed;
                fake.WriteFrameGate.Set();
            });
            recorder.WriteFrame();
            Assert.IsTrue(bg.Wait(5000));
            Assert.IsTrue(dispose.Wait(5000));
            Assert.IsTrue(disposeBlockedWhileWriting);
            Assert.IsFalse(destroyedWhileWriting);
            Assert.IsTrue(fake.Destroyed);
            Assert.AreEqual(0, fake.UsedAfterDestroy);
        }

        [TestCase((int)Status.NoSpace)]
        [TestCase((int)Status.IO)]
        public void StaleWriteFrameFaultDoesNotAffectSessionAfterSleep(int staleStatus)
        {
            var first = new FakeSession
            {
                AsleepNs = 61_250_000_000,
                WriteFrameGate = new ManualResetEventSlim(),
                WriteFrameStatus = staleStatus,
            };
            var second = new FakeSession();
            var recorder = new Recorder(first, () => second);
            try
            {
                recorder.SetConsent(Consent.Obtained, "p");
                recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).ResumeAfterSleep().Resolve());
                Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));

                Task handover = Task.Run(() =>
                {
                    Assert.IsTrue(first.WriteFrameEntered.Wait(5000));
                    recorder.Pause();
                    recorder.Resume();
                    Assert.IsTrue(recorder.Stopping.Wait(5000));
                    first.WriteFrameGate.Set();
                });

                // Main thread WriteFrame enters first session, stalls while sleep handover swaps to second,
                // then returns a failure from the superseded session.
                recorder.WriteFrame();
                Assert.IsTrue(handover.Wait(5000));
                Assert.IsTrue(recorder.IsRunning);
                Assert.IsFalse(recorder.FileFailed);
                CollectionAssert.AreEqual(new[] { "start" }, second.Lifecycle);
            }
            finally
            {
                recorder.Dispose();
            }
        }

        [Test]
        public void ExplicitStopReconcilesNativeStorageLowInSessionJson()
        {
            var fake = new FakeSession();
            Health h = default;
            h.StorageLow = true;
            fake.HealthValue = h;
            Recorder recorder = Started(fake, root);
            try
            {
                recorder.Stop();
                JObject info = Sidecar(recorder.FolderPath);
                Assert.AreEqual("ended_by_fault", (string)info["status"]);
                Assert.AreEqual("storage_low", (string)info["recordings"][0]["fault"]);
            }
            finally
            {
                recorder.Dispose();
            }
        }

        [Test]
        public void SleepHandoverReconcilesNativeStorageLowAndDoesNotResume()
        {
            var first = new FakeSession { AsleepNs = 61_250_000_000 };
            Health h = default;
            h.StorageLow = true;
            first.HealthValue = h;
            var second = new FakeSession();
            var recorder = new Recorder(first, () => second);
            recorder.SetConsent(Consent.Obtained, "p");
            recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).ResumeAfterSleep().Resolve());
            Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));
            try
            {
                recorder.Pause();
                recorder.Resume();
                Assert.IsTrue(recorder.Stopping.Wait(5000));
                Assert.IsFalse(recorder.IsRunning);
                Assert.IsFalse(recorder.TakeSleepEnd(out _));
                Assert.IsTrue(recorder.TakeFaultEnd(out FaultEnd fault));
                Assert.AreEqual("storage_low", fault.Reason);
                Assert.IsTrue(fault.Closed);
                CollectionAssert.IsEmpty(second.Lifecycle);
                JObject info = Sidecar(recorder.FolderPath);
                Assert.AreEqual("ended_by_fault", (string)info["status"]);
                Assert.AreEqual(1, ((JArray)info["recordings"]).Count);
                Assert.AreEqual("storage_low", (string)info["recordings"][0]["fault"]);
            }
            finally
            {
                recorder.Dispose();
            }
        }

        [Test]
        public void SleepHandoverWithoutResumeLatchesFileFailedFromHealth()
        {
            var fake = new FakeSession { AsleepNs = 61_250_000_000 };
            Health h = default;
            h.FileFailed = true;
            fake.HealthValue = h;
            Recorder recorder = Started(fake, root);
            try
            {
                recorder.Pause();
                recorder.Resume();
                Assert.IsTrue(recorder.Stopping.Wait(5000));
                Assert.IsTrue(recorder.FileFailed);
                Assert.IsTrue(recorder.TakeSleepEnd(out SleepEnd end));
                Assert.IsFalse(end.Closed);
                Assert.IsFalse(end.Resumed);
                JObject info = Sidecar(recorder.FolderPath);
                Assert.AreEqual("failed", (string)info["status"]);
            }
            finally
            {
                recorder.Dispose();
            }
        }

        [Test]
        public void EndPollingDoesNotBlockWhileAcquireLiveFrameHoldsLeaseLock()
        {
            var fake = new FakeSession
            {
                LiveFrames = true,
                AcquireGate = new ManualResetEventSlim(),
            };
            Recorder recorder = Started(fake, root);
            Task acquire = null;
            try
            {
                acquire = Task.Run(() =>
                {
                    if (recorder.TryAcquireLatestFrame(out LiveFrame leased)) leased.Dispose();
                });
                Assert.IsTrue(fake.AcquireEntered.Wait(5000));
                // leaseLock is held inside AcquireLiveFrame; main-thread end polling must return immediately.
                Assert.IsFalse(recorder.TakeSleepEnd(out _));
                Assert.IsFalse(recorder.TakeFaultEnd(out _));
            }
            finally
            {
                fake.AcquireGate.Set();
                if (acquire != null) Assert.IsTrue(acquire.Wait(5000));
                recorder.Dispose();
            }
        }

        [Test]
        public void DestroyRunsOutsideLeaseLockAndDuplicateFrameCopyDisposeIsSafe()
        {
            var fake = new FakeSession
            {
                LiveFrames = true,
                DestroyGate = new ManualResetEventSlim(),
            };
            Recorder recorder = Started(fake, root);
            Assert.IsTrue(recorder.TryAcquireLatestFrame(out LiveFrame leased));
            // Value-type copy of a LiveFrame struct, simulating accidental caller duplication.
            LiveFrame copy = leased;
            recorder.Dispose();
            Assert.IsFalse(fake.Destroyed);

            Task release = Task.Run(() => leased.Dispose());
            Assert.IsTrue(fake.DestroyEntered.Wait(5000));
            // Destroy() is blocked on DestroyGate; releasing the duplicate copy must not deadlock
            // on leaseLock or touch the native session being destroyed.
            Task duplicate = Task.Run(() => copy.Dispose());
            Assert.IsTrue(duplicate.Wait(5000));
            fake.DestroyGate.Set();
            Assert.IsTrue(release.Wait(5000));
            Assert.IsTrue(fake.Destroyed);
            Assert.AreEqual(0, fake.UsedAfterDestroy);
            Assert.AreEqual(0, fake.BadReleases);
        }

        [Test]
        public void SpanFromBeforeSleepCannotCloseNewFilesSpanAcrossHandover()
        {
            var first = new FakeSession { AsleepNs = 61_250_000_000 };
            var second = new FakeSession();
            var recorder = new Recorder(first, () => second);
            try
            {
                recorder.SetConsent(Consent.Obtained, "p");
                recorder.Configure(new RecordingConfig().Enable(Streams.HeadPose).ResumeAfterSleep().Resolve());
                Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));

                long spanFromFile1 = recorder.BeginSpan("trial");
                Assert.AreEqual(1L, spanFromFile1 >> 32);
                Assert.AreEqual(1L, spanFromFile1 & 0xFFFFFFFFL);

                // Concurrent loop trying to end file-1's span while sleep hands over to file 2.
                // Before the switch, EndSpan targets file 1; after the switch, it must throw and never touch file 2.
                bool stopLoop = false;
                bool sawCrossFileReject = false;
                Task racer = Task.Run(() =>
                {
                    while (!Volatile.Read(ref stopLoop))
                    {
                        try
                        {
                            recorder.EndSpan(spanFromFile1);
                        }
                        catch (ArgumentException)
                        {
                            Volatile.Write(ref sawCrossFileReject, true);
                        }
                    }
                });

                recorder.Pause();
                recorder.Resume();
                Assert.IsTrue(recorder.Stopping.Wait(5000));
                // Once file 2 is active, spin briefly so racer observes the new ActiveFile.
                for (int i = 0; i < 200 && !Volatile.Read(ref sawCrossFileReject); ++i) Thread.Sleep(1);
                Volatile.Write(ref stopLoop, true);
                Assert.IsTrue(racer.Wait(5000));

                Assert.IsTrue(sawCrossFileReject);
                Assert.AreEqual(0, second.EndedSpans);
                Assert.Throws<ArgumentException>(() => recorder.EndSpan(spanFromFile1));
                Assert.AreEqual(0, second.EndedSpans);

                long spanFromFile2 = recorder.BeginSpan("trial2");
                Assert.AreEqual(2L, spanFromFile2 >> 32);
                Assert.IsTrue(recorder.EndSpan(spanFromFile2));
                Assert.AreEqual(1, second.EndedSpans);
            }
            finally
            {
                recorder.Dispose();
            }
        }

        [Test]
        public void UnsubscribingStreamChangedInsideCallbackDoesNotThrow()
        {
            var fake = new FakeSession { Streams = 2, State = StreamState.Running };
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                int calls = 0;
                Action<string, StreamState, StreamState> handler = null;
                handler = (_, __, ___) =>
                {
                    ++calls;
                    driver.StreamChanged -= handler;
                };
                driver.StreamChanged += handler;
                Assert.DoesNotThrow(() => Call(driver, "Update"));
                Assert.AreEqual(1, calls);
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [Test]
        public void TheSourceReasonsAreTheCores()
        {
            Assert.AreEqual(0u, (uint)SourceReason.None);
            Assert.AreEqual(1u, (uint)SourceReason.PermissionMissing);
            Assert.AreEqual(2u, (uint)SourceReason.Error);
            Assert.AreEqual(4, Marshal.SizeOf(Enum.GetUnderlyingType(typeof(SourceReason))));
        }

        [Test]
        public unsafe void AllNativeInteropStructsMatchTheCoreOffsets()
        {
            static long Off(void* root, void* field) => (byte*)field - (byte*)root;

            Assert.AreEqual(48, sizeof(FrameInput));
            FrameInput fi = default;
            Assert.AreEqual(0, Off(&fi, &fi.UnityFrameCount));
            Assert.AreEqual(8, Off(&fi, &fi.UnityRealtimeS));
            Assert.AreEqual(16, Off(&fi, &fi.UnityDeltaTimeS));
            Assert.AreEqual(20, Off(&fi, &fi.CpuMainThreadMs));
            Assert.AreEqual(24, Off(&fi, &fi.CpuRenderThreadMs));
            Assert.AreEqual(28, Off(&fi, &fi.GpuFrameMs));
            Assert.AreEqual(32, Off(&fi, &fi.MainThreadCaptureMs));
            Assert.AreEqual(36, Off(&fi, &fi.Reserved0));
            Assert.AreEqual(40, Off(&fi, &fi.GcAllocatedBytes));

            Assert.AreEqual(80, sizeof(StreamStats));
            StreamStats ss = default;
            Assert.AreEqual(0, Off(&ss, &ss.FramesIn));
            Assert.AreEqual(8, Off(&ss, &ss.FramesWritten));
            Assert.AreEqual(16, Off(&ss, &ss.FramesDropped));
            Assert.AreEqual(24, Off(&ss, &ss.BytesWritten));
            Assert.AreEqual(32, Off(&ss, &ss.LastTNs));
            Assert.AreEqual(40, Off(&ss, &ss.Gaps));
            Assert.AreEqual(48, Off(&ss, &ss.RateHz));
            Assert.AreEqual(52, Off(&ss, &ss.State));
            Assert.AreEqual(56, Off(&ss, &ss.FramesWithoutPoses));
            Assert.AreEqual(64, Off(&ss, &ss.FramesInputBusy));
            Assert.AreEqual(72, Off(&ss, &ss.Reason));

            Assert.AreEqual(32, sizeof(XrHandles));
            XrHandles xr = default;
            Assert.AreEqual(0, Off(&xr, &xr.Instance));
            Assert.AreEqual(8, Off(&xr, &xr.Session));
            Assert.AreEqual(16, Off(&xr, &xr.AppSpace));
            Assert.AreEqual(24, Off(&xr, &xr.Reserved));

            Assert.AreEqual(32, sizeof(Health));
            Health h = default;
            Assert.AreEqual(0, Off(&h, &h.WriterBacklogBytes));
            Assert.AreEqual(8, Off(&h, &h.WriterLimitBytes));

            Assert.AreEqual(80, sizeof(NativeGazeSample));
            NativeGazeSample gz = default;
            Assert.AreEqual(0, Off(&gz, &gz.TNs));
            Assert.AreEqual(8, Off(&gz, gz.OriginInHeadM));
            Assert.AreEqual(20, Off(&gz, gz.DirectionInHead));
            Assert.AreEqual(32, Off(&gz, gz.OriginInWorldM));
            Assert.AreEqual(44, Off(&gz, gz.DirectionInWorld));
            Assert.AreEqual(56, Off(&gz, gz.Openness));
            Assert.AreEqual(64, Off(&gz, gz.PupilDiameter));
            Assert.AreEqual(72, Off(&gz, &gz.Flags));
            Assert.AreEqual(76, Off(&gz, &gz.Confidence));

            Assert.AreEqual(256, sizeof(NativeLiveFrame));
            NativeLiveFrame lf = default;
            Assert.AreEqual(0, Off(&lf, &lf.TNs));
            Assert.AreEqual(8, Off(&lf, &lf.RawCaptureTimeNs));
            Assert.AreEqual(16, Off(&lf, &lf.CaptureMlTimeNs));
            Assert.AreEqual(24, Off(&lf, &lf.ArrivalTNs));
            Assert.AreEqual(32, Off(&lf, &lf.FrameNumber));
            Assert.AreEqual(40, Off(&lf, &lf.Lease));
            Assert.AreEqual(48, Off(&lf, &lf.Data));
            Assert.AreEqual(56, Off(&lf, &lf.Width));
            Assert.AreEqual(60, Off(&lf, &lf.Height));
            Assert.AreEqual(64, Off(&lf, &lf.CaptureTimeSource));
            Assert.AreEqual(68, Off(&lf, &lf.IntrinsicsValid));
            Assert.AreEqual(72, Off(&lf, lf.Intrinsics));
            Assert.AreEqual(120, Off(&lf, &lf.ExposureS));
            Assert.AreEqual(128, Off(&lf, &lf.Gain));
            Assert.AreEqual(136, Off(&lf, &lf.PoseValid));
            Assert.AreEqual(140, Off(&lf, &lf.Reserved0));
            Assert.AreEqual(144, Off(&lf, lf.TMlworldCameraTxyzM));
            Assert.AreEqual(156, Off(&lf, lf.TMlworldCameraQxyzw));
            Assert.AreEqual(172, Off(&lf, lf.TWorldHeadTxyzM));
            Assert.AreEqual(184, Off(&lf, lf.TWorldHeadQxyzw));
            Assert.AreEqual(200, Off(&lf, lf.TMlworldHeadTxyzM));
            Assert.AreEqual(212, Off(&lf, lf.TMlworldHeadQxyzw));
            Assert.AreEqual(228, Off(&lf, lf.TWorldCameraTxyzM));
            Assert.AreEqual(240, Off(&lf, lf.TWorldCameraQxyzw));

            Assert.AreEqual(48, sizeof(LiveFrameStats));
            LiveFrameStats lfs = default;
            Assert.AreEqual(0, Off(&lfs, &lfs.FramesIn));
            Assert.AreEqual(8, Off(&lfs, &lfs.FramesPublished));
            Assert.AreEqual(16, Off(&lfs, &lfs.FramesSkipped));
            Assert.AreEqual(24, Off(&lfs, &lfs.FramesUnmatched));
            Assert.AreEqual(32, Off(&lfs, &lfs.FramesInvalid));
            ((uint*)((byte*)&lfs + 40))[0] = 1;
            Assert.IsTrue(lfs.ReaderFailed);

            Assert.AreEqual(32, sizeof(DeviceStatus));
            DeviceStatus ds = default;
            Assert.AreEqual(0, Off(&ds, &ds.TNs));
            Assert.AreEqual(8, Off(&ds, &ds.FreeStorageBytes));
            Assert.AreEqual(16, Off(&ds, &ds.BatteryPercent));
            Assert.AreEqual(20, Off(&ds, &ds.BatteryTemperatureDegC));
            Assert.AreEqual(24, Off(&ds, &ds.Plugged));
            Assert.AreEqual(28, Off(&ds, &ds.ThermalStatus));
        }

        [Test]
        public unsafe void HealthReadsTheCoresFlagsAsBools()
        {
            // ml2rec_health: two uint64_t, then file_failed, sync_failed, storage_low and reserved as uint32_t.
            Assert.AreEqual(32, sizeof(Health));
            Health health = default;
            uint* flags = (uint*)((byte*)&health + 16);
            flags[0] = 1;
            Assert.IsTrue(health.FileFailed);
            Assert.IsFalse(health.SyncFailed);
            Assert.IsFalse(health.StorageLow);
            flags[0] = 0;
            flags[1] = 1;
            Assert.IsFalse(health.FileFailed);
            Assert.IsTrue(health.SyncFailed);
            Assert.IsFalse(health.StorageLow);
            flags[1] = 0;
            flags[2] = 1;
            Assert.IsFalse(health.FileFailed);
            Assert.IsFalse(health.SyncFailed);
            Assert.IsTrue(health.StorageLow);
            health.FileFailed = true;
            health.StorageLow = true;
            Assert.AreEqual(1u, flags[0]);
            Assert.AreEqual(1u, flags[2]);
        }

        [Test]
        public void AfterDisposeTheAnyThreadCallsSayNo()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            recorder.Dispose();
            Assert.IsFalse(recorder.Mark("x"));
            Assert.AreEqual(0, recorder.BeginSpan("x"));
            Assert.IsFalse(recorder.EndSpan(1));
            Assert.IsFalse(recorder.TryGetLatestGaze(out _));
            Assert.IsFalse(recorder.TryGetGazeAt(1, out _));
            Assert.IsFalse(recorder.TryGetHealth(out _));
            Assert.IsFalse(recorder.TryGetDeviceStatus(out _));
            Assert.IsFalse(recorder.TryAcquireLatestFrame(out _));
            Assert.IsFalse(recorder.TryGetLiveFrameStats(out _));
            Assert.AreEqual(0, recorder.StreamCount);
            Assert.AreEqual("", recorder.GetLabel(0));
            Assert.AreEqual(default(StreamStats), recorder.GetStats(0));
            recorder.NoteState("pause");
            recorder.DiscardAsync().Wait();
            recorder.Dispose();
            Assert.AreEqual(0, fake.UsedAfterDestroy);
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public unsafe void ALiveFrameIsTheCoresMemory()
        {
            var fake = new FakeSession { LiveFrames = true };
            Recorder recorder = Started(fake, root);
            Assert.IsTrue(recorder.TryAcquireLatestFrame(out LiveFrame frame));
            Assert.AreEqual(FakeSession.FrameWidth, frame.Width);
            Assert.AreEqual(FakeSession.FrameWidth * FakeSession.FrameHeight, frame.Y.Length);
            Assert.AreEqual(FakeSession.FrameWidth * FakeSession.FrameHeight / 2, frame.UV.Length);
            Assert.AreEqual((IntPtr)fake.Pixels, (IntPtr)NativeArrayUnsafeUtility.GetUnsafeReadOnlyPtr(frame.Y));
            Assert.AreEqual(7, frame.Y[3]);
            Assert.AreEqual(9, frame.UV[3]);
            Assert.AreEqual(1, fake.Held);
            frame.Dispose();
            frame.Dispose();
            Assert.AreEqual(0, fake.Held);
            Assert.AreEqual(0, fake.BadReleases);
            recorder.Dispose();
        }

        [Test]
        public void SteadyStateHotPathCallsAllocateNothing()
        {
            var fake = new FakeSession
            {
                LiveFrames = true,
                LastRead = new DeviceStatus { TNs = 1, FreeStorageBytes = 1024, BatteryPercent = 80f },
            };
            Recorder recorder = Started(fake, root);
            try
            {
                static void ExerciseHotPath(Recorder r)
                {
                    r.WriteFrame();
                    r.GetStats(0);
                    r.TryGetHealth(out _);
                    r.TryGetDeviceStatus(out _);
                    r.TryGetLatestGaze(out _);
                    r.TryGetGazeAt(1, out _);
                    r.TryGetLiveFrameStats(out _);
                    Assert.IsTrue(r.TryAcquireLatestFrame(out LiveFrame frame));
                    frame.Dispose();
                    Assert.IsTrue(r.Mark("evt", "{}"));
                    long span = r.BeginSpan("sp", "{}");
                    Assert.AreNotEqual(0, span);
                    Assert.IsTrue(r.EndSpan(span, "{}"));
                    r.TakeSleepEnd(out _);
                    r.TakeFaultEnd(out _);
                }

                // Warm up JIT, first HeapBytes read and FakeSession's native pixel buffer.
                ExerciseHotPath(recorder);

                long before = GC.GetAllocatedBytesForCurrentThread();
                ExerciseHotPath(recorder);
                long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
                Assert.AreEqual(0, allocated);
            }
            finally
            {
                recorder.Dispose();
            }
        }

        [Test]
        public void ALiveFrameGivesItsCameraInUnitysAxes()
        {
            var fake = new FakeSession { LiveFrames = true };
            Recorder recorder = Started(fake, root);
            Assert.IsTrue(recorder.TryAcquireLatestFrame(out LiveFrame frame));
            Assert.IsTrue(frame.CameraPoseValid);
            // The recorded frame's numbers: `world`, OpenXR's axes.
            Assert.AreEqual(new UnityEngine.Vector3(1, 2, 3), frame.CameraPositionInWorld);
            Assert.AreEqual(new UnityEngine.Quaternion(0.6f, 0, 0, 0.8f), frame.CameraRotationInWorld);
            Assert.AreEqual(1234, frame.TNs);
            frame.Dispose();
            recorder.Dispose();
        }

        [Test]
        public void LeasingLiveFramesAllocatesNothing()
        {
            var fake = new FakeSession { LiveFrames = true };
            Recorder recorder = Started(fake, root);
            Assert.IsTrue(recorder.TryAcquireLatestFrame(out LiveFrame warm));
            warm.Dispose();
            long before = GC.GetAllocatedBytesForCurrentThread();
            for (int i = 0; i < 1000; ++i)
            {
                Assert.IsTrue(recorder.TryAcquireLatestFrame(out LiveFrame frame));
                if (frame.Y[0] != 7) Assert.Fail("pixels");
                frame.Dispose();
            }
            Assert.AreEqual(0, GC.GetAllocatedBytesForCurrentThread() - before);
            recorder.Dispose();
        }

        [Test]
        public void TheSessionIsFreedWhenTheLastFrameComesBack()
        {
            var fake = new FakeSession { LiveFrames = true };
            Recorder recorder = Started(fake, root);
            Assert.IsTrue(recorder.TryAcquireLatestFrame(out LiveFrame frame));
            recorder.Dispose();
            Assert.IsFalse(fake.Destroyed);
            Assert.AreEqual(7, frame.Y[0]);
            frame.Dispose();
            Assert.IsTrue(fake.Destroyed);
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public void NoLiveFramesUnlessAskedFor()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            Assert.IsFalse(recorder.TryAcquireLatestFrame(out LiveFrame frame));
            frame.Dispose();
            Assert.IsFalse(recorder.TryGetLiveFrameStats(out _));
            recorder.Dispose();
            Assert.IsTrue(fake.Destroyed);
        }

        [Test]
        public void TheDeviceStatusIsTheCoresLastRead()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            Assert.IsFalse(recorder.TryGetDeviceStatus(out _));
            fake.LastRead = new DeviceStatus { TNs = 5, FreeStorageBytes = 3L << 30, BatteryTemperatureDegC = 41, ThermalStatus = 1 };
            Assert.IsTrue(recorder.TryGetDeviceStatus(out DeviceStatus status));
            Assert.AreEqual(3L << 30, status.FreeStorageBytes);
            Assert.AreEqual(41f, status.BatteryTemperatureDegC);
            Assert.AreEqual(1, status.ThermalStatus);
            recorder.Dispose();
            Assert.IsFalse(recorder.TryGetDeviceStatus(out _));
        }

        [Test]
        public void LowMemorySignalRecordsStateAndRaisesEvent()
        {
            var fake = new FakeSession();
            Recorder recorder = Started(fake, root);
            var go = new UnityEngine.GameObject("driver");
            try
            {
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = recorder;
                int alerts = 0;
                driver.LowMemory += () => ++alerts;
                UnityEngine.TestTools.LogAssert.Expect(UnityEngine.LogType.Warning, "ml2rec: platform low-memory signal received");
                driver.OnLowMemory();
                Assert.AreEqual(1, alerts);
                CollectionAssert.Contains(fake.States, "low_memory");
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
                recorder.Dispose();
            }
        }

        [Test]
        public void EveryStartSkipsTheStreamsWhosePermissionIsMissingAndGoesOn()
        {
            Permissions.IsGranted = p => p != Permissions.Camera;
            ResolvedConfig config = new RecordingConfig().Enable(Streams.RgbCv).Enable(Streams.RgbMr).Enable(Streams.EyeGaze).Resolve();
            CollectionAssert.AreEqual(new[] { "rgb_cv", "rgb_mr" }, config.MissingPermissions()[Permissions.Camera]);
            Assert.AreEqual(1, config.MissingPermissions().Count);
            string vrs = Path.Combine(root, "x.vrs");
            foreach (Func<Recorder, Status> start in new Func<Recorder, Status>[]
                     {
                         r => r.StartSession(root, "a"), r => r.StartSessionAsync(root, "b").Result,
                         r => r.Start(vrs), r => r.StartAsync(vrs).Result,
                     })
            {
                var fake = new FakeSession();
                var recorder = new Recorder(fake);
                recorder.SetConsent(Consent.NotRequired, "test");
                recorder.Configure(config);
                LogAssert.Expect(UnityEngine.LogType.Warning, new System.Text.RegularExpressions.Regex(
                    "recording without rgb_cv \\(declare and grant android.permission.CAMERA\\), rgb_mr"));
                Assert.AreEqual(Status.Ok, start(recorder));
                CollectionAssert.AreEqual(new[] { "rgb_cv android.permission.CAMERA", "rgb_mr android.permission.CAMERA" }, fake.Skips);
                recorder.Stop();
                recorder.Dispose();
            }
        }

        [Test]
        public void MissingPermissionsListsEveryOneAStreamLacks()
        {
            Permissions.IsGranted = p => false;
            ResolvedConfig config = new RecordingConfig().Enable(Streams.EyeGaze).Resolve();
            CollectionAssert.AreEquivalent(new[] { "com.magicleap.permission.EYE_TRACKING", "com.magicleap.permission.PUPIL_SIZE" },
                                           config.MissingPermissions().Keys);
            CollectionAssert.AreEqual(new[] { "eye_gaze" }, config.MissingPermissions()["com.magicleap.permission.PUPIL_SIZE"]);
        }

        [Test]
        public void NothingIsSkippedWithEveryPermission()
        {
            var fake = new FakeSession();
            Recorder recorder = new Recorder(fake);
            recorder.SetConsent(Consent.NotRequired, "test");
            ResolvedConfig config = RecordingConfig.FromPreset("cv_mr").Resolve();
            CollectionAssert.IsEmpty(config.MissingPermissions());
            recorder.Configure(config);
            Assert.AreEqual(Status.Ok, recorder.StartSession(root, "x"));
            CollectionAssert.IsEmpty(fake.Skips);
            recorder.Dispose();
        }

        [Test]
        public void StartSessionAsyncRunsOffTheMainThreadAndCreatesTheFolder()
        {
            var fake = new FakeSession { StartGate = new ManualResetEventSlim() };
            var recorder = new Recorder(fake);
            recorder.SetConsent(Consent.NotRequired, "test");
            recorder.Configure(new RecordingConfig());

            Task<Status> starting = recorder.StartSessionAsync(root, "async");
            Assert.IsTrue(fake.StartEntered.Wait(2000));
            Assert.IsFalse(starting.IsCompleted);
            Assert.IsFalse(recorder.IsRunning);

            fake.StartGate.Set();
            Assert.AreEqual(Status.Ok, starting.GetAwaiter().GetResult());
            Assert.IsTrue(recorder.IsRunning);
            Assert.IsTrue(Directory.Exists(recorder.FolderPath));
            recorder.Dispose();
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public void StopAsyncAndDisposeWaitForAnInFlightStartAsync()
        {
            var fake = new FakeSession { StartGate = new ManualResetEventSlim() };
            var recorder = new Recorder(fake);
            recorder.SetConsent(Consent.NotRequired, "test");
            recorder.Configure(new RecordingConfig());

            Task<Status> starting = recorder.StartAsync(Path.Combine(root, "async.vrs"));
            Assert.IsTrue(fake.StartEntered.Wait(2000));

            Task stopping = recorder.StopAsync();
            Assert.IsFalse(stopping.IsCompleted);

            fake.StartGate.Set();
            stopping.GetAwaiter().GetResult();
            starting.GetAwaiter().GetResult();
            Assert.IsFalse(recorder.IsRunning);
            recorder.Dispose();
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, fake.Lifecycle);
        }

        [Test]
        public void StopDisposeAndDiscardWaitForASynchronousStart()
        {
            // Each helper opens StartGate in finally: when its assert throws, Start on this thread still returns,
            // so a regression fails the test instead of hanging the run.
            // StopAsync during sync Start waits without NullReferenceException.
            var stopFake = new FakeSession { StartGate = new ManualResetEventSlim() };
            var stopRec = new Recorder(stopFake);
            stopRec.SetConsent(Consent.NotRequired, "test");
            stopRec.Configure(new RecordingConfig());
            Task stopTrigger = Task.Run(() =>
            {
                try
                {
                    Assert.IsTrue(stopFake.StartEntered.Wait(5000));
                    Task stopping = stopRec.StopAsync();
                    Assert.IsFalse(stopping.Wait(50));
                    return stopping;
                }
                finally
                {
                    stopFake.StartGate.Set();
                }
            });
            Assert.AreEqual(Status.Ok, stopRec.Start(Path.Combine(root, "sync_stop.vrs")));
            Assert.IsTrue(stopTrigger.Wait(5000));
            stopTrigger.GetAwaiter().GetResult();
            Assert.IsFalse(stopRec.IsRunning);
            stopRec.Dispose();
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, stopFake.Lifecycle);

            // Dispose during sync StartSession waits and destroys cleanly.
            var disposeFake = new FakeSession { StartGate = new ManualResetEventSlim() };
            var disposeRec = new Recorder(disposeFake);
            disposeRec.SetConsent(Consent.NotRequired, "test");
            disposeRec.Configure(new RecordingConfig());
            Task disposeTrigger = Task.Run(() =>
            {
                try
                {
                    Assert.IsTrue(disposeFake.StartEntered.Wait(5000));
                    Task disposing = Task.Run(() => disposeRec.Dispose());
                    Assert.IsFalse(disposing.Wait(50));
                    return disposing;
                }
                finally
                {
                    disposeFake.StartGate.Set();
                }
            });
            Assert.AreEqual(Status.Ok, disposeRec.StartSession(root, "sync_dispose"));
            Assert.IsTrue(disposeTrigger.Wait(5000));
            disposeTrigger.GetAwaiter().GetResult();
            Assert.IsTrue(disposeFake.Destroyed);
            CollectionAssert.AreEqual(new[] { "start", "stop", "destroy" }, disposeFake.Lifecycle);

            // DiscardAsync during sync StartSession waits, stops, and removes the folder.
            var discardFake = new FakeSession { StartGate = new ManualResetEventSlim() };
            var discardRec = new Recorder(discardFake);
            discardRec.SetConsent(Consent.NotRequired, "test");
            discardRec.Configure(new RecordingConfig());
            Task discardTrigger = Task.Run(() =>
            {
                try
                {
                    Assert.IsTrue(discardFake.StartEntered.Wait(5000));
                    Task discarding = discardRec.DiscardAsync();
                    Assert.IsFalse(discarding.Wait(50));
                    return discarding;
                }
                finally
                {
                    discardFake.StartGate.Set();
                }
            });
            Assert.AreEqual(Status.Ok, discardRec.StartSession(root, "sync_discard"));
            Assert.IsTrue(discardTrigger.Wait(5000));
            discardTrigger.GetAwaiter().GetResult();
            Assert.IsFalse(discardRec.IsRunning);
            Assert.IsFalse(Directory.Exists(discardRec.FolderPath));
            discardRec.Dispose();
            CollectionAssert.AreEqual(new[] { "start", "stop", "discard", "destroy" }, discardFake.Lifecycle);
        }

        [Test]
        public void DriverCallbacksMayDisposeOrDetachTheRecorderSafely()
        {
            var go = new UnityEngine.GameObject("driver");
            try
            {
                // Faulted disposes and detaches.
                var faultFake = new FakeSession { WriteFrameStatus = (int)Status.NoSpace };
                Recorder faultRec = Started(faultFake, root);
                var driver = go.AddComponent<RecorderDriver>();
                driver.Recorder = faultRec;
                int faultCalls = 0;
                driver.Faulted += _ =>
                {
                    ++faultCalls;
                    faultRec.Dispose();
                    driver.Recorder = null;
                };
                UnityEngine.TestTools.LogAssert.Expect(UnityEngine.LogType.Warning, "ml2rec: free storage ran out; the recording ends");
                Call(driver, "Update");
                Assert.IsTrue(faultRec.Stopping.Wait(5000));
                Assert.DoesNotThrow(() => Call(driver, "Update"));
                Assert.AreEqual(1, faultCalls);
                Assert.AreEqual(0, faultFake.UsedAfterDestroy);

                // EndedBySleep disposes and detaches.
                var sleepFake = new FakeSession { AsleepNs = 5_000_000_000 };
                Recorder sleepRec = Started(sleepFake, root);
                driver.Recorder = sleepRec;
                int sleepCalls = 0;
                driver.EndedBySleep += _ =>
                {
                    ++sleepCalls;
                    sleepRec.Dispose();
                    driver.Recorder = null;
                };
                sleepRec.Pause();
                sleepRec.Resume();
                Assert.IsTrue(sleepRec.Stopping.Wait(5000));
                Assert.DoesNotThrow(() => Call(driver, "Update"));
                Assert.AreEqual(1, sleepCalls);
                Assert.AreEqual(0, sleepFake.UsedAfterDestroy);

                // StreamChanged disposes mid-loop both with and without detaching driver.Recorder.
                foreach (bool detach in new[] { true, false })
                {
                    var streamFake = new FakeSession
                    {
                        Streams = 2,
                        State = StreamState.Running,
                        LastRead = new DeviceStatus { ThermalStatus = 3 },
                    };
                    Recorder streamRec = Started(streamFake, root);
                    var subGo = new UnityEngine.GameObject("driver_stream");
                    try
                    {
                        var subDriver = subGo.AddComponent<RecorderDriver>();
                        subDriver.Recorder = streamRec;
                        int streamCalls = 0, thermalCalls = 0;
                        subDriver.StreamChanged += (_, __, ___) =>
                        {
                            ++streamCalls;
                            streamRec.Dispose();
                            if (detach) subDriver.Recorder = null;
                        };
                        subDriver.ThermalAlert += _ => ++thermalCalls;
                        Assert.DoesNotThrow(() => Call(subDriver, "Update"));
                        Assert.AreEqual(1, streamCalls);
                        Assert.AreEqual(0, thermalCalls);
                        Assert.AreEqual(0, streamFake.UsedAfterDestroy);
                    }
                    finally
                    {
                        UnityEngine.Object.DestroyImmediate(subGo);
                    }
                }
            }
            finally
            {
                UnityEngine.Object.DestroyImmediate(go);
            }
        }
    }

    // Records the lifecycle calls; one stream, labelled "imu".
    sealed unsafe class FakeSession : INativeSession
    {
        public int StopStatus;
        // Stop waits for it, if it is set.
        public ManualResetEventSlim StopGate;
        public readonly List<string> Lifecycle = new List<string>();
        public volatile bool Destroyed;
        public int UsedAfterDestroy;
        // Mark sets the first and waits for the second, if it is set.
        public readonly ManualResetEventSlim MarkEntered = new ManualResetEventSlim();
        public ManualResetEventSlim MarkGate;
        // With them, one frame whose luma bytes are 7 and chroma bytes 9.
        public bool LiveFrames;
        public const int FrameWidth = 8, FrameHeight = 4;
        public byte* Pixels;
        public int Held, BadReleases;

        void Note(string call)
        {
            lock (Lifecycle) Lifecycle.Add(call);
        }

        public readonly Dictionary<string, string> Tags = new Dictionary<string, string>();
        public string Config, Path;

        public int SetTag(string key, string value)
        {
            Tags[key] = value;
            return 0;
        }

        public int Configure(string json)
        {
            Config = json;
            return 0;
        }

        public readonly List<string> Skips = new List<string>();

        public int SkipStream(string stream, string permission)
        {
            Skips.Add($"{stream} {permission}");
            return 0;
        }

        // Start sets the first and waits for the second, if it is set.
        public readonly ManualResetEventSlim StartEntered = new ManualResetEventSlim();
        public ManualResetEventSlim StartGate;

        public int Start(string vrsPath)
        {
            StartEntered.Set();
            StartGate?.Wait();
            Note("start");
            Path = vrsPath;
            return 0;
        }

        public int Stop()
        {
            StopGate?.Wait();
            Note("stop");
            return StopStatus;
        }

        public int Discard()
        {
            Note("discard");
            return 0;
        }

        // WaitClosed sets the first and waits for the second, if it is set; then returns ClosedStatus.
        public readonly ManualResetEventSlim WaitClosedEntered = new ManualResetEventSlim();
        public ManualResetEventSlim CloseGate;
        public int ClosedStatus;

        public int WaitClosed()
        {
            WaitClosedEntered.Set();
            CloseGate?.Wait();
            Note("wait_closed");
            return ClosedStatus;
        }

        // WriteFrame takes this long, and keeps what the frame says the one before took.
        public int WriteFrameSleepMs;
        public float RecordedCaptureMs;

        // What WriteFrame returns.
        public int WriteFrameStatus;
        public readonly ManualResetEventSlim WriteFrameEntered = new ManualResetEventSlim();
        public ManualResetEventSlim WriteFrameGate;

        public int WriteFrame(FrameInput* input)
        {
            WriteFrameEntered.Set();
            WriteFrameGate?.Wait();
            Use();
            RecordedCaptureMs = input->MainThreadCaptureMs;
            if (WriteFrameSleepMs > 0) Thread.Sleep(WriteFrameSleepMs);
            return WriteFrameStatus;
        }

        public int Mark(string name, string payloadJson, long tNs)
        {
            MarkEntered.Set();
            MarkGate?.Wait();
            return Use();
        }

        public int BeginSpan(string name, string payloadJson, long tNs, out long id)
        {
            id = 1;
            return Use();
        }

        public int EndedSpans;

        public int EndSpan(long id, string payloadJson, long tNs)
        {
            if (id != 1) return (int)Status.InvalidArg;
            ++EndedSpans;
            return Use();
        }
        public readonly List<string> States = new List<string>();
        public readonly List<string> StatePayloads = new List<string>();
        public int NoteState(string name, string payloadJson)
        {
            lock (States)
            {
                States.Add(name);
                StatePayloads.Add(payloadJson);
            }
            return Use();
        }

        // What Resume says the device slept.
        public long AsleepNs;

        public int Pause()
        {
            Note("pause");
            return Use();
        }

        public int Resume(out long asleepNs)
        {
            Note("resume");
            asleepNs = AsleepNs;
            return Use();
        }

        // StopAfterSleep waits for it, if it is set.
        public ManualResetEventSlim SleepGate;

        public int StopAfterSleep()
        {
            SleepGate?.Wait();
            Note("stop_after_sleep");
            return StopStatus;
        }

        int Use()
        {
            if (Destroyed) Interlocked.Increment(ref UsedAfterDestroy);
            return 0;
        }
        public int Streams = 1;

        public int StreamCount()
        {
            Use();
            return Labels?.Length ?? Streams;
        }

        // The streams' labels, if set; otherwise every one is imu.
        public string[] Labels;

        public int StreamLabel(int stream, byte* label, uint capacity)
        {
            Use();
            if (Labels != null)
            {
                for (int i = 0; i < Labels[stream].Length; ++i) label[i] = (byte)Labels[stream][i];
                label[Labels[stream].Length] = 0;
                return 0;
            }
            label[0] = (byte)'i';
            label[1] = (byte)'m';
            label[2] = (byte)'u';
            label[3] = 0;
            return 0;
        }

        public StreamState State;

        public int GetStats(int stream, out StreamStats stats)
        {
            Use();
            stats = default;
            stats.State = State;
            return 0;
        }

        public Health HealthValue;

        public int GetHealth(out Health health)
        {
            health = HealthValue;
            return Use();
        }

        // What GetDeviceStatus gives; none before the first read.
        public DeviceStatus? LastRead;

        public int GetDeviceStatus(out DeviceStatus status)
        {
            Use();
            status = LastRead ?? default;
            return LastRead.HasValue ? 0 : (int)Status.State;
        }

        public int LatestGaze(NativeGazeSample* sample) => Use();
        public int GazeAt(long tNs, NativeGazeSample* sample) => Use();
        public string LastError() => "";

        public readonly ManualResetEventSlim AcquireEntered = new ManualResetEventSlim();
        public ManualResetEventSlim AcquireGate;

        public int AcquireLiveFrame(NativeLiveFrame* frame)
        {
            AcquireEntered.Set();
            AcquireGate?.Wait();
            Use();
            if (!LiveFrames) return (int)Status.Unsupported;
            if (Pixels == null)
            {
                Pixels = (byte*)Marshal.AllocHGlobal(FrameWidth * FrameHeight * 3 / 2);
                for (int i = 0; i < FrameWidth * FrameHeight * 3 / 2; ++i) Pixels[i] = (byte)(i < FrameWidth * FrameHeight ? 7 : 9);
            }
            *frame = default;
            frame->TNs = 1234;
            frame->Lease = 5;
            frame->Data = Pixels;
            frame->Width = FrameWidth;
            frame->Height = FrameHeight;
            frame->TWorldCameraTxyzM[0] = 1;
            frame->TWorldCameraTxyzM[1] = 2;
            frame->TWorldCameraTxyzM[2] = 3;
            frame->TWorldCameraQxyzw[0] = 0.6f;
            frame->TWorldCameraQxyzw[3] = 0.8f;
            ++Held;
            return 0;
        }

        public int ReleaseLiveFrame(ulong lease)
        {
            Use();
            if (lease != 5 || Held == 0)
            {
                ++BadReleases;
                return (int)Status.InvalidArg;
            }
            --Held;
            return 0;
        }

        // Each app stream write: the stream's index, the time and the bytes; and what it returns.
        public readonly List<(int Stream, long TNs, byte[] Bytes)> AppWrites = new List<(int, long, byte[])>();
        public int AppWriteStatus;

        public int AppStreamWrite(int stream, long tNs, void* data, uint size)
        {
            Use();
            var bytes = new byte[size];
            Marshal.Copy((IntPtr)data, bytes, 0, (int)size);
            lock (AppWrites) AppWrites.Add((stream, tNs, bytes));
            return AppWriteStatus;
        }

        public int LiveFrameStats(out LiveFrameStats stats)
        {
            stats = default;
            Use();
            return LiveFrames ? 0 : (int)Status.Unsupported;
        }

        public readonly ManualResetEventSlim DestroyEntered = new ManualResetEventSlim();
        public ManualResetEventSlim DestroyGate;

        public void Destroy()
        {
            DestroyEntered.Set();
            DestroyGate?.Wait();
            Note("destroy");
            Destroyed = true;
            if (Pixels != null) Marshal.FreeHGlobal((IntPtr)Pixels);
            Pixels = null;
        }
    }
}
