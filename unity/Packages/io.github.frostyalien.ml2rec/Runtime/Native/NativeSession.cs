using System;
using System.Threading;

namespace Ml2Rec.Native
{
    // A session of the native core as Recorder uses it, so that tests can stand in for the core.
    internal unsafe interface INativeSession
    {
        int SetTag(string key, string value);
        int Configure(string json);
        int SkipStream(string stream, string permission);
        int Start(string vrsPath);
        int Stop();
        int StopAfterSleep();
        int WaitClosed();
        int Discard();
        int WriteFrame(FrameInput* input);
        int Mark(string name, string payloadJson, long tNs);
        int BeginSpan(string name, string payloadJson, long tNs, out long id);
        int EndSpan(long id, string payloadJson, long tNs);
        int NoteState(string name, string payloadJson);
        int Pause();
        int Resume(out long asleepNs);
        int StreamCount();
        int StreamLabel(int stream, byte* label, uint capacity);
        int GetStats(int stream, out StreamStats stats);
        int GetHealth(out Health health);
        int GetDeviceStatus(out DeviceStatus status);
        int LatestGaze(NativeGazeSample* sample);
        int GazeAt(long tNs, NativeGazeSample* sample);
        int AcquireLiveFrame(NativeLiveFrame* frame);
        int ReleaseLiveFrame(ulong lease);
        int LiveFrameStats(out LiveFrameStats stats);
        int AppStreamWrite(int stream, long tNs, void* data, uint size);
        string LastError();
        void Destroy();
    }

    sealed unsafe class NativeSession : INativeSession
    {
        IntPtr s;

        NativeSession(IntPtr s) => this.s = s;

        public static int Create(out INativeSession session)
        {
            int status = NativeMethods.ml2rec_session_create(out IntPtr s);
            session = new NativeSession(s);
            return status;
        }

        public int SetTag(string key, string value) => NativeMethods.ml2rec_session_set_tag(s, key, value);
        public int Configure(string json) => NativeMethods.ml2rec_session_configure(s, json);
        public int SkipStream(string stream, string permission) => NativeMethods.ml2rec_session_skip_stream(s, stream, permission);
        public int Start(string vrsPath) => NativeMethods.ml2rec_session_start(s, vrsPath);
        public int Stop() => NativeMethods.ml2rec_session_stop(s);
        public int StopAfterSleep() => NativeMethods.ml2rec_session_stop_after_sleep(s);
        public int WaitClosed() => NativeMethods.ml2rec_session_wait_closed(s);
        public int Discard() => NativeMethods.ml2rec_session_discard(s);
        public int WriteFrame(FrameInput* input) => NativeMethods.ml2rec_session_write_frame(s, input);
        public int Mark(string name, string payloadJson, long tNs) => NativeMethods.ml2rec_session_mark(s, name, payloadJson, tNs);
        public int BeginSpan(string name, string payloadJson, long tNs, out long id) => NativeMethods.ml2rec_session_begin_span(s, name, payloadJson, tNs, out id);
        public int EndSpan(long id, string payloadJson, long tNs) => NativeMethods.ml2rec_session_end_span(s, id, payloadJson, tNs);
        public int NoteState(string name, string payloadJson) => NativeMethods.ml2rec_session_note_state(s, name, payloadJson);
        public int Pause() => NativeMethods.ml2rec_session_pause(s);
        public int Resume(out long asleepNs) => NativeMethods.ml2rec_session_resume(s, out asleepNs);
        public int StreamCount() => NativeMethods.ml2rec_session_stream_count(s);
        public int StreamLabel(int stream, byte* label, uint capacity) => NativeMethods.ml2rec_session_stream_label(s, stream, label, capacity);
        public int GetStats(int stream, out StreamStats stats) => NativeMethods.ml2rec_session_get_stats(s, stream, out stats);
        public int GetHealth(out Health health) => NativeMethods.ml2rec_session_get_health(s, out health);
        public int GetDeviceStatus(out DeviceStatus status) => NativeMethods.ml2rec_session_get_device_status(s, out status);
        public int LatestGaze(NativeGazeSample* sample) => NativeMethods.ml2rec_session_latest_gaze(s, sample);
        public int GazeAt(long tNs, NativeGazeSample* sample) => NativeMethods.ml2rec_session_gaze_at(s, tNs, sample);
        public int AcquireLiveFrame(NativeLiveFrame* frame) => NativeMethods.ml2rec_session_acquire_live_frame(s, frame);
        public int ReleaseLiveFrame(ulong lease) => NativeMethods.ml2rec_session_release_live_frame(s, lease);
        public int LiveFrameStats(out LiveFrameStats stats) => NativeMethods.ml2rec_session_live_frame_stats(s, out stats);
        public int AppStreamWrite(int stream, long tNs, void* data, uint size) => NativeMethods.ml2rec_app_stream_write(s, stream, tNs, data, size);
        public string LastError() => NativeMethods.LastError();
        // The core refuses a null session, so a call after this one fails instead of using freed memory.
        public void Destroy()
        {
            IntPtr handle = Interlocked.Exchange(ref s, IntPtr.Zero);
            if (handle != IntPtr.Zero) NativeMethods.ml2rec_session_destroy(handle);
        }
    }
}
