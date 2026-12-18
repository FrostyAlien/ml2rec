using System;
using System.Runtime.InteropServices;

namespace Ml2Rec.Native
{
    /// <summary>The native core's C ABI. Only available in Android players.</summary>
    public static unsafe class NativeMethods
    {
        const string Lib = "ml2rec";
        internal const uint AbiVersion = 16;

#if UNITY_ANDROID && !UNITY_EDITOR
        public const bool Available = true;
#else
        public const bool Available = false;
#endif

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern uint ml2rec_abi_version();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr ml2rec_version_string();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr ml2rec_last_error();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern uint ml2rec_struct_size(uint structId);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern long ml2rec_clock_monotonic_ns();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern long ml2rec_clock_boottime_ns();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr ml2rec_xr_hook_get_instance_proc_addr(IntPtr runtimeGetInstanceProcAddr);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_xr_set_handles(ref XrHandles handles);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_xr_predicted_display_time(out long xrTime, out long tNs);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_xr_world_from_app(float* txyzM, float* qxyzw);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_android_set_context(IntPtr javaVm, IntPtr context);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_create(out IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern void ml2rec_session_destroy(IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_set_tag(IntPtr session, [MarshalAs(UnmanagedType.LPStr)] string key, [MarshalAs(UnmanagedType.LPStr)] string value);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_configure(IntPtr session, [MarshalAs(UnmanagedType.LPUTF8Str)] string json);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_start(IntPtr session, [MarshalAs(UnmanagedType.LPStr)] string path);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_stop(IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_stop_after_sleep(IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_wait_closed(IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_discard(IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_write_frame(IntPtr session, FrameInput* input);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_mark(IntPtr session, [MarshalAs(UnmanagedType.LPUTF8Str)] string name, [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson, long tNs);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_begin_span(IntPtr session, [MarshalAs(UnmanagedType.LPUTF8Str)] string name, [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson, long tNs, out long id);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_end_span(IntPtr session, long id, [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson, long tNs);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_note_state(IntPtr session, [MarshalAs(UnmanagedType.LPUTF8Str)] string name, [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_pause(IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_resume(IntPtr session, out long asleepNs);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_stream_count(IntPtr session);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_stream_label(IntPtr session, int stream, byte* label, uint capacity);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_get_stats(IntPtr session, int stream, out StreamStats stats);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_get_health(IntPtr session, out Health health);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_get_device_status(IntPtr session, out DeviceStatus status);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_latest_gaze(IntPtr session, NativeGazeSample* sample);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_gaze_at(IntPtr session, long tNs, NativeGazeSample* sample);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_acquire_live_frame(IntPtr session, NativeLiveFrame* frame);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_release_live_frame(IntPtr session, ulong lease);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_live_frame_stats(IntPtr session, out LiveFrameStats stats);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_create(ref NativeLiveCameraConfig config, out IntPtr camera);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_start(IntPtr camera);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_stop(IntPtr camera);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_pause(IntPtr camera);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_resume(IntPtr camera, out long asleepNs);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_acquire_frame(IntPtr camera, NativeLiveFrame* frame);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_release_frame(IntPtr camera, ulong lease);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_stats(IntPtr camera, out LiveFrameStats stats);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_live_camera_get_state(IntPtr camera, out LiveCameraState state, out uint recordingAttached);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern void ml2rec_live_camera_destroy(IntPtr camera);

        public static string LastError() => Marshal.PtrToStringAnsi(ml2rec_last_error()) ?? "";

        /// <summary>Compares every mirrored struct's size with the native library's. Returns the first mismatch, or null.</summary>
        public static string CheckAbi()
        {
            uint version = ml2rec_abi_version();
            if (version != AbiVersion) return $"ABI version {version}, expected {AbiVersion}";
            (uint id, int size, string name)[] checks =
            {
                (4, sizeof(FrameInput), nameof(FrameInput)),
                (5, sizeof(StreamStats), nameof(StreamStats)),
                (6, sizeof(XrHandles), nameof(XrHandles)),
                (7, sizeof(Health), nameof(Health)),
                (8, sizeof(NativeGazeSample), nameof(NativeGazeSample)),
                (9, sizeof(NativeLiveFrame), nameof(NativeLiveFrame)),
                (10, sizeof(LiveFrameStats), nameof(LiveFrameStats)),
                (11, sizeof(DeviceStatus), nameof(DeviceStatus)),
                (12, sizeof(NativeLiveCameraConfig), nameof(NativeLiveCameraConfig)),
            };
            foreach (var (id, size, name) in checks)
            {
                uint native = ml2rec_struct_size(id);
                if (native != size) return $"{name}: C# {size} bytes, native {native}";
            }
            return null;
        }
    }
}
