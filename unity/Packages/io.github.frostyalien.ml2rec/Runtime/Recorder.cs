using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Ml2Rec.Native;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Ml2Rec
{
    /// <summary>
    /// One recording session: a VRS file and its streams. Configure, Start, call WriteFrame once
    /// per Unity frame (RecorderDriver does this), then Stop.
    /// </summary>
    public sealed unsafe class Recorder : IDisposable
    {
        // The active session, its 1-based file index and its app streams' indices, published together, so that BeginSpan,
        // EndSpan and app stream writes read a consistent set across a sleep.
        sealed class ActiveFile
        {
            public readonly INativeSession Session;
            public readonly int Number;
            public readonly int[] AppIndex;  // by AppStream slot; empty before Configure
            public ActiveFile(INativeSession session, int number, int[] appIndex = null)
            {
                Session = session;
                Number = number;
                AppIndex = appIndex ?? Array.Empty<int>();
            }
        }

        // The file being recorded; after a sleep with ResumeAfterSleep, the next one's. Those before are in ended.
        volatile ActiveFile active;
        readonly List<INativeSession> ended = new List<INativeSession>();
        readonly Func<INativeSession> nextSession;
        // What every file of the recording gets.
        readonly Dictionary<string, string> tags = new Dictionary<string, string>();
        string configJson;
        IReadOnlyList<AppDeclaration> apps = Array.Empty<AppDeclaration>();
        bool resumeAfterSleep;
        IReadOnlyList<string> streams = Array.Empty<string>();
        string firstPath, path;
        // The any-thread calls under way; Closed is added when Dispose begins, which then waits for them.
        int calls;
        const int Closed = int.MinValue;
        // Start, stop, discard and the sleep hand-over change these under it. An explicit stop wins over the hand-over:
        // once stopWanted, the next file does not go on.
        readonly object lifecycle = new object();
        volatile bool running;
        bool starting;
        bool startedNative;
        Task startTask;
        bool paused;
        volatile bool stopWanted;  // also read by app stream writes, on any thread
        Task stopping;
        // The stop's, once the core's stop has returned: the file closed, or still closing past the core's 10 s bound.
        Task stopBounded = Task.CompletedTask;
        volatile bool discarded;
        bool consentGiven;
        string preset = "";
        SessionFolder folder;
        long lastCaptureTicks;
        long heapBytes;
        double nextHeapRead;
        readonly FrameTiming[] timings = new FrameTiming[1];
        // Live frames the app holds; the native session is freed after the last one comes back.
        readonly object leaseLock = new object();
        int leases;
        bool destroyWhenReturned;
        bool sessionsDetached;
        // Stops whose file may still be closing; Dispose leaves freeing the sessions to the last one's end.
        int stopsRunning;
        bool destroyWhenStopped;
        // Leaf lock for sleep/fault end notifications, decoupled from leaseLock so per-frame Update never blocks on leases.
        readonly object endLock = new object();
        bool hasSleepEnd;
        bool hasFaultEnd;
        SleepEnd? sleepEnd;  // under endLock
        FaultEnd? faultEnd;  // under endLock
        volatile bool fileFailed;

        /// <summary>True from Start until a stop, a discard, or a sleep or a fault that ends the file.</summary>
        public bool IsRunning => running;

        /// <summary>
        /// True once a write to the file has failed, for example because the disk is full. Every stream
        /// is then Failed and nothing more is recorded. Known about a second after the write.
        /// </summary>
        public bool FileFailed
        {
            get => fileFailed;
            private set => fileFailed = value;
        }

        /// <summary>
        /// How long the last WriteFrame took on the main thread, in milliseconds; 0 before the first. The next frame
        /// records it in the unity_frame stream as main_thread_capture_ms. Main thread.
        /// </summary>
        public double LastWriteFrameMs => lastCaptureTicks * 1000.0 / Stopwatch.Frequency;

        /// <summary>
        /// Makes the native session. Throws PlatformNotSupportedException outside a Magic Leap 2 player, the
        /// Editor included, and InvalidOperationException if the native library does not match the package.
        /// </summary>
        public Recorder() : this(NativeMethods.Available, NativeMethods.CheckAbi, CreateSession)
        {
        }

        // The ABI is checked before any other native call: a mismatch makes none.
        internal Recorder(bool available, Func<string> checkAbi, Func<INativeSession> create)
        {
            if (!available) throw new PlatformNotSupportedException("ml2rec runs on Magic Leap 2 only");
            string abi = checkAbi();
            if (abi != null) throw new InvalidOperationException("ml2rec ABI mismatch: " + abi);
#if UNITY_ANDROID && !UNITY_EDITOR
            using (AndroidJavaObject context = UnityEngine.Android.AndroidApplication.currentContext.Call<AndroidJavaObject>("getApplicationContext"))
                NativeMethods.ml2rec_android_set_context(AndroidJNI.GetJavaVM(), context.GetRawObject());
#endif
            active = new ActiveFile(create(), 0);
            nextSession = create;
        }

        static INativeSession CreateSession()
        {
            int status = NativeSession.Create(out INativeSession session);
            if (status != 0) throw new InvalidOperationException($"ml2rec create: {(Status)status} {session.LastError()}");
            return session;
        }

        // `next` makes the session of each file after a sleep.
        internal Recorder(INativeSession native, Func<INativeSession> next = null)
        {
            active = new ActiveFile(native, 0);
            nextSession = next;
        }

        /// <summary>
        /// A file tag, before Start; every file of the recording gets it. Throws once started, and for the key config_json,
        /// which the core writes.
        /// </summary>
        public void SetTag(string key, string value)
        {
            Check(active.Session.SetTag(key, value), "set_tag");
            tags[key] = value;
        }

        /// <summary>
        /// The streams to record. Once, before Start. Throws a ConfigException with every mistake the resolver finds, and an
        /// InvalidOperationException for one that only the core finds, such as an odd video width or an app stream's name.
        /// </summary>
        public ResolvedConfig Configure(RecordingConfig config)
        {
            ResolvedConfig resolved = config.Resolve();
            Configure(resolved);
            return resolved;
        }

        /// <summary>
        /// Like Configure(RecordingConfig), for a configuration resolved already. Also tags the file with the
        /// requested configuration, the app's id and version, the Unity and OS versions and the device id.
        /// </summary>
        public void Configure(ResolvedConfig config)
        {
            preset = config.Preset;
            SetTag("requested_config_json", config.RequestedJson);
            SetTag("app_id", Application.identifier);
            SetTag("app_version", Application.version);
            SetTag("unity_version", Application.unityVersion);
            SetTag("os_version", SystemInfo.operatingSystem);
            SetTag("device_id", SystemInfo.deviceUniqueIdentifier);
            Check(active.Session.Configure(config.Json), "configure");
            apps = config.AppDeclarations;
            active = new ActiveFile(active.Session, active.Number, AppIndices(active.Session));
            configJson = config.Json;
            resumeAfterSleep = config.ResumeAfterSleep;
            streams = config.Streams;
        }

        // Before anything is made, on the main thread: consent given. Returns the grant snapshot: each stream whose
        // permission the app does not hold, which the start skips. Android's permission calls need the main thread.
        List<(string Stream, string Permission)> CheckCanStart()
        {
            if (!consentGiven) throw new InvalidOperationException("start: SetConsent has not been called");
            return ResolvedConfig.Skips(streams);
        }

        // Leaves the snapshot's streams out of a configured session, before it starts.
        static void Skip(INativeSession session, List<(string Stream, string Permission)> skips)
        {
            if (skips.Count == 0) return;
            var named = new List<string>();
            foreach (var (stream, permission) in skips)
            {
                Expect(session, session.SkipStream(stream, permission), "skip_stream");
                named.Add($"{stream} (declare and grant {permission})");
            }
            UnityEngine.Debug.LogWarning("ml2rec: recording without " + string.Join(", ", named));
        }

        /// <summary>
        /// Says whether the people recorded agreed, and under which protocol. Start throws without it: the
        /// library never assumes consent.
        /// </summary>
        public void SetConsent(Consent consent, string protocolId)
        {
            if (string.IsNullOrEmpty(protocolId)) throw new ArgumentException("a protocol id is needed", nameof(protocolId));
            SetTag("consent", consent == Consent.Obtained ? "obtained" : "not_required");
            SetTag("protocol_id", protocolId);
            consentGiven = true;
        }

        /// <summary>The folder of the recording, or null for one that Start made.</summary>
        public string FolderPath => folder?.Path;

        /// <summary>
        /// Like Start, into a new folder under root: recording.vrs, and session.json, which tells what it is
        /// and whether it was stopped cleanly. The folder is named after the time, the app and the label.
        /// </summary>
        public Status StartSession(string root, string label)
        {
            var skips = CheckCanStart();
            return RunStart(() =>
            {
                SessionFolder created = null;
                try
                {
                    var info = new JObject { ["app_id"] = Application.identifier, ["app_version"] = Application.version, ["preset"] = preset };
                    created = SessionFolder.Create(root, DateTime.UtcNow, Application.identifier, label, info);
                    lock (lifecycle) folder = created;
                    return StartNative(System.IO.Path.Combine(created.Path, SessionFolder.Recording), skips);
                }
                catch
                {
                    try
                    {
                        created?.Delete();
                    }
                    finally
                    {
                        lock (lifecycle)
                        {
                            if (ReferenceEquals(folder, created)) folder = null;
                        }
                    }
                    throw;
                }
            });
        }

        /// <summary>
        /// Like StartSession, but creates the folder and opens the recording on a background thread so Unity's
        /// main thread does not stall. Must be called from the main thread.
        /// </summary>
        public Task<Status> StartSessionAsync(string root, string label)
        {
            var skips = CheckCanStart();
            // Application properties require Unity's main thread; snapshot before moving off-thread.
            string appId = Application.identifier;
            string appVersion = Application.version;
            return RunStartAsync(() =>
            {
                var info = new JObject { ["app_id"] = appId, ["app_version"] = appVersion, ["preset"] = preset };
                SessionFolder created = SessionFolder.Create(root, DateTime.UtcNow, appId, label, info);
                lock (lifecycle) folder = created;
                try
                {
                    return StartNative(System.IO.Path.Combine(created.Path, SessionFolder.Recording), skips);
                }
                catch
                {
                    try
                    {
                        created.Delete();
                    }
                    finally
                    {
                        lock (lifecycle)
                        {
                            if (ReferenceEquals(folder, created)) folder = null;
                        }
                    }
                    throw;
                }
            });
        }

        /// <summary>
        /// Opens the file. Returns the first stream failure (the session still runs), or Ok. A
        /// camera opens in the background: check its stream's state for StreamState.Failed.
        /// Throws InvalidOperationException without SetConsent, before any file is made. A stream whose permission
        /// the app does not hold is skipped: it stays in the file, empty, and the recording goes on without it (ResolvedConfig.MissingPermissions
        /// tells which beforehand; its stats say StreamState.Unavailable).
        /// One recording at a time: throws until another recorder's Stop, or the task of its StopAsync,
        /// has completed.
        /// </summary>
        public Status Start(string vrsPath)
        {
            var skips = CheckCanStart();
            return RunStart(() => StartNative(vrsPath, skips));
        }

        /// <summary>
        /// Like Start, but opens the file and starts the native streams on a background thread so Unity's main
        /// thread does not drop frames. StopAsync and Dispose wait for an in-flight start to complete first.
        /// </summary>
        public Task<Status> StartAsync(string vrsPath)
        {
            var skips = CheckCanStart();
            return RunStartAsync(() => StartNative(vrsPath, skips));
        }

        Status RunStart(Func<Status> work)
        {
            var done = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            lock (lifecycle)
            {
                if (running || starting || stopWanted || discarded || Volatile.Read(ref calls) < 0)
                    throw new InvalidOperationException("start: session is already starting, running, or stopped");
                starting = true;
                startTask = done.Task;
            }
            try
            {
                return work();
            }
            finally
            {
                lock (lifecycle) starting = false;
                done.TrySetResult(true);
            }
        }

        Task<Status> RunStartAsync(Func<Status> work)
        {
            lock (lifecycle)
            {
                if (running || starting || stopWanted || discarded || Volatile.Read(ref calls) < 0)
                    throw new InvalidOperationException("start: session is already starting, running, or stopped");
                starting = true;
                Task<Status> task = Task.Run(() =>
                {
                    try
                    {
                        return work();
                    }
                    catch
                    {
                        lock (lifecycle) starting = false;
                        throw;
                    }
                });
                startTask = task;
                return task;
            }
        }

        Status StartNative(string vrsPath, List<(string Stream, string Permission)> skips)
        {
            INativeSession session = active.Session;
            Skip(session, skips);
            var status = (Status)session.Start(vrsPath);
            if (status == Status.IO || status == Status.State || status == Status.InvalidArg || status == Status.Internal)
                throw new InvalidOperationException($"start: {status} {session.LastError()}");
            lock (lifecycle)
            {
                firstPath = path = vrsPath;
                active = new ActiveFile(session, 1, active.AppIndex);
                starting = false;
                startedNative = true;
                if (!stopWanted)
                {
                    paused = false;
                    running = true;
                }
            }
            return status;
        }

        /// <summary>One call per Unity frame, on the main thread. Allocates nothing.</summary>
        public void WriteFrame()
        {
            if (!running || !Enter()) return;
            INativeSession faultedSession = null;
            try
            {
                if (!running) return;
                long start = Stopwatch.GetTimestamp();
                FrameTimingManager.CaptureFrameTimings();
                uint n = FrameTimingManager.GetLatestTimings(1, timings);
                FrameInput input;
                input.UnityFrameCount = Time.frameCount;
                input.UnityDeltaTimeS = Time.unscaledDeltaTime;
                input.CpuMainThreadMs = n > 0 ? (float)timings[0].cpuMainThreadFrameTime : float.NaN;
                // ML2 reports 0 for these: that means not measured.
                input.CpuRenderThreadMs = n > 0 && timings[0].cpuRenderThreadFrameTime > 0 ? (float)timings[0].cpuRenderThreadFrameTime : float.NaN;
                input.GpuFrameMs = n > 0 && timings[0].gpuFrameTime > 0 ? (float)timings[0].gpuFrameTime : float.NaN;
                input.MainThreadCaptureMs = (float)LastWriteFrameMs;
                input.Reserved0 = 0;
                input.GcAllocatedBytes = HeapBytes();
                // Last, so that it is as close as possible to the core's CLOCK_MONOTONIC read.
                input.UnityRealtimeS = Time.realtimeSinceStartupAsDouble;
                INativeSession session = active.Session;
                int status = session.WriteFrame(&input);
                if (status == (int)Status.IO)
                {
                    lock (lifecycle)
                    {
                        if (ReferenceEquals(session, active.Session)) FileFailed = true;
                    }
                }
                else if (status == (int)Status.NoSpace)
                {
                    faultedSession = session;
                }
                lastCaptureTicks = Stopwatch.GetTimestamp() - start;
            }
            finally
            {
                Exit();
            }
            if (faultedSession != null) EndByFault(faultedSession, "storage_low");
        }

        // The core has stopped capture: the file is closed here, as by a stop, and session.json says why it ended.
        void EndByFault(INativeSession faultedSession, string fault)
        {
            lock (lifecycle)
            {
                if (!running || !ReferenceEquals(active.Session, faultedSession)) return;
                running = false;
                startedNative = false;
                paused = false;
                UnityEngine.Debug.LogWarning("ml2rec: free storage ran out; the recording ends");
                RunStop(late =>
                {
                    int status = AfterClose(faultedSession, faultedSession.Stop(), late);
                    bool closed = ClosedCleanly(faultedSession, status, out Health _, propagateFailure: true);
                    TryWriteFolder(faultedSession, closed ? "ended_by_fault" : "failed", withStreams: true, fault: fault);
                    lock (endLock)
                    {
                        faultEnd = new FaultEnd(fault, closed);
                        Volatile.Write(ref hasFaultEnd, true);
                    }
                    Check(faultedSession, status, "stop after a fault");
                });
            }
        }

        /// <summary>
        /// Records an instant. The payload is JSON. Any thread; allocates nothing. For something drawn, pass
        /// Clock.PredictedDisplayTimeNs. tNs is 0 for now, and must be within a second of it. Returns false
        /// when not recording, once disposed, and when 63 MiB of events already wait for the storage, as in a
        /// stall (the last of the 64 MiB is kept for the recorder's own): the event is then dropped and counted in
        /// the events stream's stats. Throws an
        /// ArgumentException for a name over 256 bytes, a payload that is not JSON or over 65536 bytes, and
        /// a time out of its limits.
        /// </summary>
        public bool Mark(string name, string payloadJson = null, long tNs = 0)
        {
            if (!Enter()) return false;
            try
            {
                return Event(active.Session.Mark(name, payloadJson, tNs));
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// Like Mark, for something that lasts. Returns the span, for EndSpan; 0 when not recording or when the
        /// span is dropped, as Mark returns false, and also while 4096 spans are open. The file's span_id is
        /// its low 32 bits; the high ones number the file, after a sleep with ResumeAfterSleep.
        /// </summary>
        public long BeginSpan(string name, string payloadJson = null, long tNs = 0)
        {
            if (!Enter()) return 0;
            try
            {
                ActiveFile current = active;
                return Event(current.Session.BeginSpan(name, payloadJson, tNs, out long id)) ? (long)current.Number << 32 | id : 0;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// Ends a span. False when not recording, for span 0, which BeginSpan gives when not recording, and when
        /// the end is dropped as Mark's event is: the span then stays open. Throws an ArgumentException if the
        /// span is not open, a span begun in the file before a sleep included, and for a payload or time as Mark does.
        /// </summary>
        public bool EndSpan(long span, string payloadJson = null, long tNs = 0)
        {
            if (span == 0 || !Enter()) return false;
            try
            {
                ActiveFile current = active;
                if (span >> 32 != current.Number)
                    throw new ArgumentException("ml2rec event: the span was begun in the file before a sleep", nameof(span));
                return Event(current.Session.EndSpan(span & 0xFFFFFFFFL, payloadJson, tNs));
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// The app paused, as OnApplicationPause(true) says; RecorderDriver calls it. The recording goes on, with a gap
        /// until the resume.
        /// </summary>
        internal void Pause()
        {
            lock (lifecycle)
            {
                if (!running || paused) return;
                paused = true;
            }
            if (!Enter()) return;
            try
            {
                active.Session.Pause();
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// The app resumed. After a sleep of the headset the file ends: it is closed on a background thread without
        /// waiting for the cameras, and, with ResumeAfterSleep, the recording goes on in the next file. TakeSleepEnd
        /// tells it once that is done.
        /// </summary>
        internal void Resume()
        {
            lock (lifecycle)
            {
                if (!running || !paused) return;
                paused = false;
            }
            if (!Enter()) return;
            long asleepNs;
            try
            {
                active.Session.Resume(out asleepNs);
            }
            finally
            {
                Exit();
            }
            if (asleepNs > 0 && running) EndAfterSleep(asleepNs * 1e-9);
        }

        void EndAfterSleep(double asleepS)
        {
            // The grant snapshot for the next file, on the main thread and before anything changes. If Android cannot
            // be asked, the recording does not go on; the sleep's file still closes.
            List<(string Stream, string Permission)> skips = null;
            if (resumeAfterSleep)
            {
                try
                {
                    skips = ResolvedConfig.Skips(streams);
                }
                catch (Exception e)
                {
                    UnityEngine.Debug.LogWarning("ml2rec: the recording does not go on after the sleep: the permissions could not be read: " + e.Message);
                }
            }
            lock (lifecycle)
            {
                if (!running) return;
                running = false;
                startedNative = false;
                paused = false;
                RunStop(late => HandOver(asleepS, skips, late));
            }
        }

        // The sleep's file closes; with ResumeAfterSleep and no stop wanted, the next one starts. Its task is the stop
        // that a Stop in this window returns: it ends when nothing records.
        void HandOver(double asleepS, List<(string Stream, string Permission)> skips, TaskCompletionSource<bool> late)
        {
            INativeSession slept = active.Session;
            int status = AfterClose(slept, slept.StopAfterSleep(), late);
            bool closed = ClosedCleanly(slept, status, out Health health);
            if (health.StorageLow)
            {
                if (health.FileFailed) FileFailed = true;
                TryWriteFolder(slept, closed ? "ended_by_fault" : "failed", withStreams: true, fault: "storage_low");
                lock (endLock)
                {
                    faultEnd = new FaultEnd("storage_low", closed);
                    Volatile.Write(ref hasFaultEnd, true);
                }
                if (status != 0) throw new InvalidOperationException($"ml2rec stop after a sleep: {(Status)status} {slept.LastError()}");
                return;
            }
            TryWriteFolder(slept, closed ? "ended_by_sleep" : "failed", withStreams: true, asleepS: asleepS);
            bool resumed = skips != null && GoOn(skips, late);
            if (!resumed && ReferenceEquals(active.Session, slept) && health.FileFailed) FileFailed = true;
            lock (endLock)
            {
                sleepEnd = new SleepEnd(asleepS, closed, resumed);
                Volatile.Write(ref hasSleepEnd, true);
            }
            if (!resumed && status != 0) throw new InvalidOperationException($"ml2rec stop after a sleep: {(Status)status} {slept.LastError()}");
        }

        // Starts the next file, configured and tagged as the first, and tagged as going on from the one before. False if
        // it does not start, or if a stop came meanwhile; a file started before the stop came is stopped at once.
        bool GoOn(List<(string Stream, string Permission)> skips, TaskCompletionSource<bool> late)
        {
            lock (lifecycle)
            {
                if (stopWanted) return false;
            }
            string before = System.IO.Path.GetFileName(path);
            int nextFile = active.Number + 1;
            string next = folder != null
                ? System.IO.Path.Combine(folder.Path, SessionFolder.FileName(nextFile))
                : System.IO.Path.Combine(System.IO.Path.GetDirectoryName(firstPath),
                    System.IO.Path.GetFileNameWithoutExtension(firstPath) + "_" + nextFile + System.IO.Path.GetExtension(firstPath));
            INativeSession session = null;
            int[] appIndex = null;
            try
            {
                session = nextSession();
                foreach (KeyValuePair<string, string> tag in tags) Expect(session, session.SetTag(tag.Key, tag.Value), "set_tag");
                Expect(session, session.SetTag("continues_file", before), "set_tag");
                Expect(session, session.Configure(configJson), "configure");
                appIndex = AppIndices(session);
                Skip(session, skips);
                folder?.Begin(System.IO.Path.GetFileName(next), before);
                var status = (Status)session.Start(next);
                if (status == Status.IO || status == Status.State || status == Status.InvalidArg || status == Status.Internal)
                    throw new InvalidOperationException($"start: {status} {session.LastError()}");
            }
            catch (Exception e)
            {
                UnityEngine.Debug.LogWarning("ml2rec: the recording does not go on after the sleep: " + e.Message);
                if (folder != null && folder.Current == System.IO.Path.GetFileName(next)) TryWriteFolder(null, "failed");
                session?.Destroy();
                return false;
            }
            bool goOn;
            lock (lifecycle)
            {
                lock (leaseLock)
                {
                    ended.Add(active.Session);
                    active = new ActiveFile(session, active.Number + 1, appIndex);
                }
                path = next;
                FileFailed = false;
                goOn = !stopWanted;
                paused = false;
                running = goOn;
                startedNative = goOn;
            }
            if (goOn) return true;
            int stopped = AfterClose(session, session.Stop(), late);
            bool stoppedClosed = ClosedCleanly(session, stopped, out Health stoppedHealth, propagateFailure: true);
            if (stoppedHealth.StorageLow)
                TryWriteFolder(session, stoppedClosed ? "ended_by_fault" : "failed", withStreams: true, fault: "storage_low");
            else
                TryWriteFolder(session, stoppedClosed ? "complete" : "failed", withStreams: true);
            return false;
        }

        static void Expect(INativeSession session, int status, string what)
        {
            if (status != 0) throw new InvalidOperationException($"{what}: {(Status)status} {session.LastError()}");
        }

        /// <summary>How a sleep ended the recording, once its file is closed; once. RecorderDriver raises EndedBySleep with it.</summary>
        internal bool TakeSleepEnd(out SleepEnd end) => TakeEnd(ref hasSleepEnd, ref sleepEnd, out end);

        /// <summary>How a fault ended the recording, once its file is closed; once. RecorderDriver raises Faulted with it.</summary>
        internal bool TakeFaultEnd(out FaultEnd end) => TakeEnd(ref hasFaultEnd, ref faultEnd, out end);

        bool TakeEnd<T>(ref bool hasEnd, ref T? slot, out T end) where T : struct
        {
            if (!Volatile.Read(ref hasEnd))
            {
                end = default;
                return false;
            }
            lock (endLock)
            {
                end = slot.GetValueOrDefault();
                bool taken = slot.HasValue && !discarded;
                slot = null;
                Volatile.Write(ref hasEnd, false);
                return taken;
            }
        }

        internal void NoteState(string name, string payloadJson = null)
        {
            if (!Enter()) return;
            try
            {
                active.Session.NoteState(name, payloadJson);
            }
            finally
            {
                Exit();
            }
        }

        // Each app stream's index in a configured session: its label's.
        int[] AppIndices(INativeSession session)
        {
            if (apps.Count == 0) return Array.Empty<int>();
            var index = new int[apps.Count];
            int count = session.StreamCount();
            for (int k = 0; k < apps.Count; ++k)
            {
                index[k] = -1;
                for (int i = 0; i < count && index[k] < 0; ++i)
                    if (ReadLabel(session, i) == apps[k].Name) index[k] = i;
            }
            return index;
        }

        /// <summary>
        /// The handle to write an app stream that the configuration registered with RegisterStream&lt;T&gt;, for the same T.
        /// After Configure; it serves every file of the recording, the files after a sleep included. Throws
        /// InvalidOperationException before Configure and ArgumentException for a name not registered or another T.
        /// </summary>
        public AppStream<T> AppStream<T>(string name) where T : unmanaged
        {
            if (configJson == null) throw new InvalidOperationException("AppStream: Configure first");
            for (int k = 0; k < apps.Count; ++k)
            {
                if (apps[k].Name != name) continue;
                if (apps[k].Type != typeof(T))
                    throw new ArgumentException($"AppStream: {name} is registered as {apps[k].Type.Name}, not {typeof(T).Name}");
                return new AppStream<T>(this, name, k, apps[k].Bytes);
            }
            throw new ArgumentException($"AppStream: no app stream {name} is registered");
        }

        // Any thread: the record goes to the file that is active now, or nowhere.
        internal int AppWrite(int slot, long tNs, void* data, uint size)
        {
            if (!Enter()) return (int)Status.State;
            try
            {
                // A stop or a discard asked for ends admission now, before its worker stops the core.
                if (stopWanted) return (int)Status.State;
                ActiveFile file = active;
                return slot < file.AppIndex.Length && file.AppIndex[slot] >= 0
                    ? file.Session.AppStreamWrite(file.AppIndex[slot], tNs, data, size)
                    : (int)Status.State;
            }
            finally
            {
                Exit();
            }
        }

        bool Enter()
        {
            if (Interlocked.Increment(ref calls) > 0) return true;
            Interlocked.Decrement(ref calls);
            return false;
        }

        void Exit() => Interlocked.Decrement(ref calls);

        static bool Event(int status)
        {
            if (status == (int)Status.InvalidArg)
                throw new ArgumentException("ml2rec event: the name, the payload, the time or the span is out of its limits");
            return status == (int)Status.Ok;
        }

        // Too slow to read on every frame.
        long HeapBytes()
        {
            double now = Time.realtimeSinceStartupAsDouble;
            if (now >= nextHeapRead)
            {
                nextHeapRead = now + 1;
                heapBytes = GC.GetTotalMemory(false);
            }
            return heapBytes;
        }

        /// <summary>Every stream of the session, once it is configured. 0 once disposed.</summary>
        public int StreamCount
        {
            get
            {
                if (!Enter()) return 0;
                try
                {
                    return active.Session.StreamCount();
                }
                finally
                {
                    Exit();
                }
            }
        }

        string ReadLabel(INativeSession session, int stream)
        {
            byte* label = stackalloc byte[128];
            Check(session, session.StreamLabel(stream, label, 128), "stream_label");
            return Marshal.PtrToStringAnsi((IntPtr)label);
        }

        /// <summary>The label of a stream, from 0 to StreamCount - 1.</summary>
        public string GetLabel(int stream)
        {
            if (!Enter()) return "";
            try
            {
                return ReadLabel(active.Session, stream);
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>A stream's counters and state. Usable after the stop too, until Dispose.</summary>
        public StreamStats GetStats(int stream)
        {
            if (!Enter()) return default;
            try
            {
                active.Session.GetStats(stream, out StreamStats s);
                return s;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>How far the file's writer is behind. Usable after the stop too, until Dispose. False before start or once disposed.</summary>
        public bool TryGetHealth(out Health health)
        {
            health = default;
            if (!Enter()) return false;
            try
            {
                return active.Session.GetHealth(out health) == (int)Status.Ok;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// What the device said last: thermal status, battery and free storage, read every 5 s by the device_status
        /// stream. Any thread; allocates nothing and calls no other process. False when not recording and before the
        /// first read.
        /// </summary>
        public bool TryGetDeviceStatus(out DeviceStatus status)
        {
            status = default;
            if (!Enter()) return false;
            try
            {
                return active.Session.GetDeviceStatus(out status) == (int)Status.Ok;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>The newest gaze sample, about 20 ms old. False if there is none. Any thread; allocates nothing.</summary>
        public bool TryGetLatestGaze(out GazeSample sample)
        {
            sample = default;
            if (!Enter()) return false;
            try
            {
                NativeGazeSample n;
                bool ok = active.Session.LatestGaze(&n) == (int)Status.Ok;
                if (ok) sample = GazeSample.From(n);
                return ok;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// The gaze at a time in the last two seconds, such as a frame's, between the samples around it.
        /// False if they are missing, invalid or too far apart: nothing is guessed.
        /// </summary>
        public bool TryGetGazeAt(long tNs, out GazeSample sample)
        {
            sample = default;
            if (!Enter()) return false;
            try
            {
                NativeGazeSample n;
                bool ok = active.Session.GazeAt(tNs, &n) == (int)Status.Ok;
                if (ok) sample = GazeSample.From(n);
                return ok;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// Leases the newest frame of the RGB camera, with live_frame_interval_frames set on rgb_cv. Any thread;
        /// allocates nothing and copies no pixels. Dispose the frame soon: each lease keeps a slot of a ring of
        /// four, and with three older frames held newer ones are skipped and counted, never recorded ones. A
        /// lease may outlive Stop; Dispose of the recorder frees the session after the last one is returned.
        /// Until a newer frame arrives, the same frame is leased again; each lease is disposed on its own.
        /// False when not recording, before the first frame, and without live frames.
        /// </summary>
        public bool TryAcquireLatestFrame(out LiveFrame frame)
        {
            frame = default;
            if (!Enter()) return false;
            try
            {
                NativeLiveFrame n;
                INativeSession session;
                lock (leaseLock)
                {
                    if (sessionsDetached) return false;
                    session = active.Session;
                    if (session.AcquireLiveFrame(&n) != (int)Status.Ok) return false;
                    ++leases;
                }
                try
                {
                    frame = new LiveFrame(this, session, n);
                    return true;
                }
                catch
                {
                    ReleaseFrame(session, n.Lease);
                    throw;
                }
            }
            finally
            {
                Exit();
            }
        }

        // To the session of the file the frame came from. Returns true if the lease was actually released.
        internal bool ReleaseFrame(INativeSession session, ulong lease)
        {
            List<INativeSession> detached = null;
            lock (leaseLock)
            {
                if (sessionsDetached) return false;
                if (session.ReleaseLiveFrame(lease) != (int)Status.Ok) return false;
                if (--leases == 0 && destroyWhenReturned) detached = DetachSessions();
            }
            DestroyDetached(detached);
            return true;
        }

        // Under leaseLock. Detaches every native session once so Destroy() runs outside leaseLock.
        List<INativeSession> DetachSessions()
        {
            if (sessionsDetached) return null;
            sessionsDetached = true;
            var detached = new List<INativeSession>(ended.Count + 1);
            detached.AddRange(ended);
            ended.Clear();
            detached.Add(active.Session);
            return detached;
        }

        static void DestroyDetached(List<INativeSession> sessions)
        {
            if (sessions == null) return;
            foreach (INativeSession session in sessions) session.Destroy();
        }

        /// <summary>What became of the live frames since the start. False without them, and once disposed.</summary>
        public bool TryGetLiveFrameStats(out LiveFrameStats stats)
        {
            stats = default;
            if (!Enter()) return false;
            try
            {
                return active.Session.LiveFrameStats(out stats) == (int)Status.Ok;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// Stops capture and closes the file, blocking for most of a second when cameras run, and on a stalled disk
        /// until the file is closed: see StopAsync.
        /// </summary>
        public void Stop()
        {
            StopAsync().GetAwaiter().GetResult();
        }

        /// <summary>
        /// Like Stop, but on a background thread. The task completes when the file is closed. GetStats and
        /// GetLabel stay usable; WriteFrame does nothing from here on. While a sleep's file closes, it ends the
        /// recording there: with ResumeAfterSleep the next file does not go on. If the file has not closed 10 s
        /// after the cameras, as on a stalled disk, session.json says "closing", and the task waits on for the
        /// close, then says "complete" or "failed".
        /// </summary>
        public Task StopAsync() => StopAsync(out _);

        // `bounded`: the stop's, once the core's stop has returned, the file closed or still closing.
        Task StopAsync(out Task bounded)
        {
            lock (lifecycle)
            {
                Task stop = BeginStop();
                bounded = ReferenceEquals(stop, stopping) ? stopBounded : stop;
                return stop;
            }
        }

        // Under lifecycle.
        Task BeginStop()
        {
            stopWanted = true;
            if (starting)
            {
                if (stopping != null) return stopping;
                Task pendingStart = startTask;
                return RunStop(late =>
                {
                    Finish(pendingStart);
                    bool needStop;
                    INativeSession session;
                    lock (lifecycle)
                    {
                        needStop = startedNative;
                        startedNative = false;
                        running = false;
                        session = active.Session;
                    }
                    if (needStop) Ended(session, late);
                });
            }
            // While a sleep hands over to the next file, its task: the next file then does not go on.
            if (!running) return stopping ?? Task.CompletedTask;
            running = false;
            startedNative = false;
            INativeSession current = active.Session;
            return RunStop(late => Ended(current, late));
        }

        bool ClosedCleanly(INativeSession session, int status, out Health health, bool propagateFailure = false)
        {
            if (session.GetHealth(out health) != (int)Status.Ok) health = default;
            bool failed = FileFailed || health.FileFailed;
            if (propagateFailure && failed) FileFailed = true;
            return status == (int)Status.Ok && !failed;
        }

        void Ended(INativeSession session, TaskCompletionSource<bool> late)
        {
            int status = AfterClose(session, session.Stop(), late);
            bool closed = ClosedCleanly(session, status, out Health health, propagateFailure: true);
            if (health.StorageLow)
                TryWriteFolder(session, closed ? "ended_by_fault" : "failed", withStreams: true, fault: "storage_low");
            else
                TryWriteFolder(session, closed ? "complete" : "failed", withStreams: true);
            Check(session, status, "stop");
        }

        // Runs a stop on a background thread; under lifecycle. Its body completes `late` if the file is still closing
        // past the core's bound: the stop at quit and Dispose wait no longer than that, and a Dispose made meanwhile
        // leaves freeing the sessions to the stop's end.
        Task RunStop(Action<TaskCompletionSource<bool>> body)
        {
            var late = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            lock (leaseLock) ++stopsRunning;
            stopping = Task.Run(() =>
            {
                try
                {
                    body(late);
                }
                finally
                {
                    List<INativeSession> detached = null;
                    lock (leaseLock)
                    {
                        if (--stopsRunning == 0 && destroyWhenStopped)
                        {
                            destroyWhenStopped = false;
                            if (leases > 0) destroyWhenReturned = true;
                            else detached = DetachSessions();
                        }
                    }
                    DestroyDetached(detached);
                }
            });
            stopBounded = Task.WhenAny(stopping, late.Task);
            return stopping;
        }

        // Sidecar updates may fail on a full or stalled disk; log and carry on so WaitClosed and end events still run.
        void TryWriteFolder(INativeSession session, string status, bool withStreams = false, double? asleepS = null, string fault = null)
        {
            if (folder == null) return;
            try
            {
                folder.Write(status, withStreams && session != null ? StreamsInfo(session) : null, asleepS, fault);
            }
            catch (Exception e)
            {
                UnityEngine.Debug.LogWarning("ml2rec: could not update session.json: " + e.Message);
            }
        }

        // What a stop of the core came to. Past its 10 s bound on the file's close, `late` completes first (so quit
        // and Dispose never block on a stalled disk), session.json says "closing" if writable, and this always waits
        // on for the close's own result.
        int AfterClose(INativeSession session, int status, TaskCompletionSource<bool> late, bool writeClosing = true)
        {
            if (status != (int)Status.Closing) return status;
            UnityEngine.Debug.LogWarning("ml2rec: the file is still closing after 10 s; the stop waits for it");
            late.TrySetResult(true);
            if (writeClosing) TryWriteFolder(session, "closing", withStreams: true);
            return session.WaitClosed();
        }

        // The sleep's hand-over, for tests.
        internal Task Stopping => stopping;

        /// <summary>
        /// Stops on a background thread and deletes the recording, with its folder if it has one. After Stop or
        /// StopAsync, it waits for the stop to finish, then deletes.
        /// </summary>
        public Task DiscardAsync()
        {
            lock (lifecycle)
            {
                if (discarded || Volatile.Read(ref calls) < 0 || (!running && !starting && stopping == null))
                    return stopping ?? Task.CompletedTask;
                discarded = true;
                stopWanted = true;
                // Wait for an in-flight stop (even if started during starting) before deleting the folder.
                Task wait = stopping ?? (starting ? startTask : null);
                Task waitBounded = stopping != null ? stopBounded : null;
                bool waitWasStart = stopping == null && starting;
                bool wasRunning = running;
                running = false;
                if (wasRunning) startedNative = false;
                return RunStop(late =>
                {
                    // A failed stop or start is cleaned up all the same.
                    if (wait != null)
                    {
                        if (waitBounded != null)
                        {
                            Finish(waitBounded);
                            if (!wait.IsCompleted) late.TrySetResult(true);
                        }
                        Finish(wait);
                    }
                    bool needStop = wasRunning;
                    if (waitWasStart)
                    {
                        lock (lifecycle)
                        {
                            needStop = startedNative;
                            startedNative = false;
                        }
                    }
                    INativeSession current = active.Session;
                    if (needStop) AfterClose(current, current.Stop(), late, writeClosing: false);
                    if (waitWasStart && !needStop) return;
                    foreach (INativeSession before in ended) before.Discard();
                    int status = current.Discard();
                    folder?.Delete();
                    Check(current, status, "discard");
                });
            }
        }

        // For RecorderDriver at quit: stops whatever records, a sleep's next file too, and waits, but not for a file still
        // closing past the core's bound: session.json may then stay at "recording" or "closing". Throws only if this stop fails.
        internal void StopForQuit()
        {
            bool active;
            lock (lifecycle) active = running || starting;
            Task stop = StopAsync(out Task bounded);
            bounded.Wait();
            if (active && stop.IsCompleted) stop.GetAwaiter().GetResult();
        }

        // Called only from RunStop where stopsRunning > 0 keeps sessions alive even after Dispose sets Closed.
        JArray StreamsInfo(INativeSession session)
        {
            var streams = new JArray();
            int count = session.StreamCount();
            for (int i = 0; i < count; ++i)
            {
                session.GetStats(i, out StreamStats s);
                streams.Add(new JObject
                {
                    ["label"] = ReadLabel(session, i), ["state"] = s.State.ToString(), ["frames_in"] = s.FramesIn, ["frames_written"] = s.FramesWritten,
                    ["frames_dropped"] = s.FramesDropped, ["bytes_written"] = s.BytesWritten,
                });
            }
            return streams;
        }

        /// <summary>
        /// Stops, waits for the calls under way on other threads, and frees the session, or, while the app holds live
        /// frames, has the last one returned free it. Throws if the stop it makes fails, but not again for a stop
        /// made before, which has told its failure. It does not wait for a file still closing past the stop's 10 s
        /// bound: the stop's task frees the session once the file is closed.
        /// </summary>
        public void Dispose()
        {
            int c;
            do
            {
                c = Volatile.Read(ref calls);
                if (c < 0) return;
            } while (Interlocked.CompareExchange(ref calls, c | Closed, c) != c);
            // Native calls are short: a mark copies its payload, a gaze query reads a ring.
            var spin = new SpinWait();
            while (Volatile.Read(ref calls) != Closed) spin.SpinOnce();
            bool stoppedBefore;
            lock (lifecycle) stoppedBefore = !running && !starting;
            try
            {
                Task stop = StopAsync(out Task bounded);
                bounded.Wait();
                // A file still closing tells its end in the stop's task, not here.
                if (!stoppedBefore && stop.IsCompleted) stop.GetAwaiter().GetResult();
            }
            finally
            {
                List<INativeSession> detached = null;
                lock (leaseLock)
                {
                    if (stopsRunning > 0) destroyWhenStopped = true;
                    else if (leases > 0) destroyWhenReturned = true;
                    else detached = DetachSessions();
                }
                DestroyDetached(detached);
            }
        }

        // Waits for a task whose failure its own caller sees.
        static void Finish(Task task)
        {
            try
            {
                task.Wait();
            }
            catch (AggregateException)
            {
            }
        }

        void Check(int status, string what) => Check(active.Session, status, what);

        static void Check(INativeSession session, int status, string what)
        {
            if (status != 0) throw new InvalidOperationException($"ml2rec {what}: {(Status)status} {session.LastError()}");
        }
    }

    /// <summary>How a sleep of the headset ended a recording.</summary>
    public readonly struct SleepEnd
    {
        /// <summary>How long the headset slept.</summary>
        public double AsleepS { get; }
        /// <summary>Whether the file was closed cleanly. It says that a sleep ended it, and so does session.json.</summary>
        public bool Closed { get; }
        /// <summary>Whether the recording goes on in the next file of its folder.</summary>
        public bool Resumed { get; }

        internal SleepEnd(double asleepS, bool closed, bool resumed)
        {
            AsleepS = asleepS;
            Closed = closed;
            Resumed = resumed;
        }
    }

    /// <summary>How a fault ended a recording.</summary>
    public readonly struct FaultEnd
    {
        /// <summary>What ended it: "storage_low", free storage under 128 MiB. The events stream says the same.</summary>
        public string Reason { get; }
        /// <summary>Whether the file was closed cleanly. It says what ended it, and so does session.json.</summary>
        public bool Closed { get; }

        internal FaultEnd(string reason, bool closed)
        {
            Reason = reason;
            Closed = closed;
        }
    }
}
