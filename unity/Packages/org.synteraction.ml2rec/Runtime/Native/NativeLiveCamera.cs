using System;
using System.Threading;

namespace Ml2Rec.Native
{
    internal unsafe interface INativeLiveCamera
    {
        int Start();
        int Stop();
        int Pause();
        int Resume(out long asleepNs);
        int AcquireFrame(NativeLiveFrame* frame);
        int ReleaseFrame(ulong lease);
        int GetStats(out LiveFrameStats stats);
        int GetState(out LiveCameraState state, out uint recordingAttached);
        string LastError();
        void Destroy();
    }

    sealed unsafe class NativeLiveCamera : INativeLiveCamera
    {
        IntPtr camera;

        public NativeLiveCamera(NativeLiveCameraConfig config)
        {
            int status = NativeMethods.ml2rec_live_camera_create(ref config, out camera);
            if (status == (int)Status.InvalidArg) throw new ArgumentException(LastError(), nameof(config));
            if (status != 0) throw new InvalidOperationException($"ml2rec camera create: {(Status)status} {LastError()}");
        }

        public int Start() => NativeMethods.ml2rec_live_camera_start(camera);
        public int Stop() => NativeMethods.ml2rec_live_camera_stop(camera);
        public int Pause() => NativeMethods.ml2rec_live_camera_pause(camera);
        public int Resume(out long asleepNs) => NativeMethods.ml2rec_live_camera_resume(camera, out asleepNs);
        public int AcquireFrame(NativeLiveFrame* frame) => NativeMethods.ml2rec_live_camera_acquire_frame(camera, frame);
        public int ReleaseFrame(ulong lease) => NativeMethods.ml2rec_live_camera_release_frame(camera, lease);
        public int GetStats(out LiveFrameStats stats) => NativeMethods.ml2rec_live_camera_stats(camera, out stats);
        public int GetState(out LiveCameraState state, out uint recordingAttached) =>
            NativeMethods.ml2rec_live_camera_get_state(camera, out state, out recordingAttached);
        public string LastError() => NativeMethods.LastError();

        public void Destroy()
        {
            IntPtr handle = Interlocked.Exchange(ref camera, IntPtr.Zero);
            if (handle != IntPtr.Zero) NativeMethods.ml2rec_live_camera_destroy(handle);
        }
    }
}
