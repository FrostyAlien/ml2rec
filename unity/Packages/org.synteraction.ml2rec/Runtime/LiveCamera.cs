using System;
using System.Threading;
using System.Threading.Tasks;
using Ml2Rec.Native;

namespace Ml2Rec
{
    /// <summary>Settings copied when the camera is created. Live dimensions preserve the capture aspect ratio.</summary>
    public sealed class LiveCameraConfig
    {
        /// <summary>CV capture width in pixels, even and from 16 to 4096.</summary>
        public uint Width = 1440;
        /// <summary>CV capture height in pixels, even and from 16 to 4096.</summary>
        public uint Height = 1080;
        /// <summary>Capture frames per second, from 1 to 60.</summary>
        public float Fps = 30f;
        /// <summary>Live width in pixels. Zero derives it from LiveHeight or keeps the capture width.</summary>
        public uint LiveWidth;
        /// <summary>Live height in pixels. Zero derives it from LiveWidth or keeps the capture height.</summary>
        public uint LiveHeight;
        /// <summary>Offer every Nth frame to the app, from 1 to 60. Recording keeps the full rate.</summary>
        public uint IntervalFrames = 1;

        internal NativeLiveCameraConfig Native => new NativeLiveCameraConfig
        {
            Width = Width,
            Height = Height,
            Fps = Fps,
            LiveWidth = LiveWidth,
            LiveHeight = LiveHeight,
            IntervalFrames = IntervalFrames,
        };
    }

    /// <summary>The persistent CV camera's state, independent of any recording.</summary>
    public enum LiveCameraState : uint
    {
        /// <summary>Created and ready to start.</summary>
        Idle = 0,
        /// <summary>Opening or waiting for the first image.</summary>
        Starting = 1,
        /// <summary>Receiving camera images.</summary>
        Running = 2,
        /// <summary>Closing or closed for a standby pause.</summary>
        Paused = 3,
        /// <summary>Camera open, capture or pose lookup failed. A lost camera can reopen on resume.</summary>
        Failed = 4,
        /// <summary>Stopped. Create another camera to start again.</summary>
        Stopped = 5,
    }

    /// <summary>
    /// Keeps CV frames available before, during and between recordings. The four in-memory slots need
    /// no SetConsent call. Recording still requires Recorder.SetConsent. LiveCamera never requests
    /// SleepTimeout.NeverSleep. Enable Ml2RecFeature for T_world_camera, otherwise its values are NaN.
    /// </summary>
    public sealed unsafe class LiveCamera : IDisposable, ILiveFrameOwner
    {
        readonly INativeLiveCamera native;
        readonly object lifecycle = new object();
        readonly object leaseLock = new object();
        const int Closed = int.MinValue;
        int calls;
        bool starting, started, paused;
        Task stopping;
        int leases;
        bool disposePending, destroyed;

        /// <summary>Allocates the ring without opening CV. No Recorder is needed. Null selects defaults.</summary>
        public LiveCamera(LiveCameraConfig config = null)
        {
            string abi = NativeMethods.Available
                ? NativeMethods.CheckAbi()
                : throw new PlatformNotSupportedException("ml2rec runs on Magic Leap 2 only");
            if (abi != null) throw new InvalidOperationException("ml2rec ABI mismatch: " + abi);
            native = new NativeLiveCamera((config ?? new LiveCameraConfig()).Native);
        }

        internal LiveCamera(INativeLiveCamera camera) => native = camera;

        /// <summary>
        /// Starts opening CV. Throws InvalidOperationException if CAMERA permission is missing or CV is
        /// already in use. Check State for completion or failure.
        /// </summary>
        public Status Start()
        {
            BeginStart();
            return StartNative();
        }

        /// <summary>Checks permission on the calling thread and starts the native workers off-thread.</summary>
        public Task<Status> StartAsync()
        {
            BeginStart();
            return Task.Run(StartNative);
        }

        void BeginStart()
        {
            if (!Recorder.PermissionGranted(Permissions.Camera))
                throw new InvalidOperationException($"start: not granted: {Permissions.Camera}. Ask with Permissions.Request first");
            lock (lifecycle)
            {
                if (starting || started || stopping != null || !Enter())
                    throw new InvalidOperationException("live camera is already starting, running or stopped");
                starting = true;
            }
        }

        Status StartNative()
        {
            try
            {
                Check(native.Start(), "start");
                lock (lifecycle)
                {
                    started = true;
                    if (paused && stopping == null) paused = native.Pause() == 0;
                }
                return Status.Ok;
            }
            finally
            {
                lock (lifecycle)
                {
                    if (!started) paused = false;
                    starting = false;
                    Monitor.PulseAll(lifecycle);
                }
                Exit();
            }
        }

        /// <summary>Closes CV in the background while on standby. An attached recording keeps CV open.</summary>
        public void Pause()
        {
            lock (lifecycle)
            {
                if ((!started && !starting) || paused || stopping != null || !Enter()) return;
                try
                {
                    paused = !started || native.Pause() == 0;
                }
                finally
                {
                    Exit();
                }
            }
        }

        /// <summary>
        /// Returns time asleep in ns, or zero without sleep. Resume only acts after Pause, so to
        /// reopen a camera lost in the foreground, call Pause then Resume or attach a recording.
        /// </summary>
        public long Resume()
        {
            lock (lifecycle)
            {
                if (!paused || stopping != null || !Enter()) return 0;
                try
                {
                    paused = false;
                    return started && native.Resume(out long asleepNs) == 0 ? asleepNs : 0;
                }
                finally
                {
                    Exit();
                }
            }
        }

        /// <summary>Stops once, waiting up to two seconds for camera close. Stop the recording first.</summary>
        public void Stop() => StopAsync().GetAwaiter().GetResult();

        /// <summary>Stops off-thread after any start in progress. Repeated calls share the stop.</summary>
        public Task StopAsync()
        {
            lock (lifecycle)
            {
                if (stopping != null) return stopping;
                if (!Enter()) return Task.CompletedTask;
                return stopping = Task.Run(StopNative);
            }
        }

        void StopNative()
        {
            try
            {
                lock (lifecycle)
                {
                    while (starting) Monitor.Wait(lifecycle);
                }
                Check(native.Stop(), "stop");
            }
            finally
            {
                Exit();
            }
        }

        internal void StopForQuit() => Stop();

        void Check(int status, string operation)
        {
            if (status != 0) throw new InvalidOperationException($"ml2rec live camera {operation}: {(Status)status} {native.LastError()}");
        }

        bool Enter()
        {
            if (Interlocked.Increment(ref calls) > 0) return true;
            Interlocked.Decrement(ref calls);
            return false;
        }

        void Exit() => Interlocked.Decrement(ref calls);

        /// <summary>Current state, or Stopped after disposal.</summary>
        public LiveCameraState State => GetState(out _);

        /// <summary>Whether a recording currently shares this camera.</summary>
        public bool IsRecordingAttached
        {
            get
            {
                GetState(out bool attached);
                return attached;
            }
        }

        /// <summary>Reads state and recording attachment in one native call. Any thread, no allocation.</summary>
        public LiveCameraState GetState(out bool recordingAttached)
        {
            recordingAttached = false;
            if (!Enter()) return LiveCameraState.Stopped;
            try
            {
                Check(native.GetState(out LiveCameraState state, out uint attached), "get state");
                recordingAttached = attached != 0;
                return state;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>Cumulative live frame counters. Any thread. False after disposal.</summary>
        public bool GetStats(out LiveFrameStats stats)
        {
            stats = default;
            if (!Enter()) return false;
            try
            {
                return native.GetStats(out stats) == 0;
            }
            finally
            {
                Exit();
            }
        }

        /// <summary>
        /// Leases the latest NV12 frame without copying pixels or allocating. Any thread. False when
        /// unavailable. Dispose each lease promptly so the camera can reuse its slot.
        /// </summary>
        public bool TryAcquireLatestFrame(out LiveFrame frame)
        {
            frame = default;
            if (!Enter()) return false;
            try
            {
                NativeLiveFrame n;
                lock (leaseLock)
                {
                    if (native.AcquireFrame(&n) != 0) return false;
                    ++leases;
                }
                try
                {
                    frame = new LiveFrame(this, native, n);
                    return true;
                }
                catch
                {
                    ReleaseFrame(n.Lease);
                    throw;
                }
            }
            finally
            {
                Exit();
            }
        }

        bool ILiveFrameOwner.ReleaseFrame(object token, ulong lease) =>
            ReferenceEquals(token, native) && ReleaseFrame(lease);

        bool ReleaseFrame(ulong lease)
        {
            bool destroy;
            lock (leaseLock)
            {
                if (destroyed || native.ReleaseFrame(lease) != 0) return false;
                --leases;
                destroy = destroyed = disposePending && leases == 0;
            }
            if (destroy) native.Destroy();
            return true;
        }

        /// <summary>Stops the camera. Leases remain readable until returned, then the ring is freed.</summary>
        public void Dispose()
        {
            Task stop;
            lock (lifecycle)
            {
                if (Volatile.Read(ref calls) < 0) return;
                // Admit the shared stop before closing entry to new calls.
                stop = StopAsync();
                Interlocked.Add(ref calls, Closed);
            }
            try
            {
                stop.GetAwaiter().GetResult();
            }
            catch (Exception)
            {
                // A driver may still call StopForQuit after disposal.
                lock (lifecycle) stopping = Task.CompletedTask;
            }
            finally
            {
                var spin = new SpinWait();
                while (Volatile.Read(ref calls) != Closed) spin.SpinOnce();
                bool destroy;
                lock (leaseLock)
                {
                    disposePending = true;
                    destroy = destroyed = leases == 0;
                }
                if (destroy) native.Destroy();
            }
        }
    }
}
