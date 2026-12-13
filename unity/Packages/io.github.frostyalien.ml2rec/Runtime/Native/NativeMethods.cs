using System;
using System.Runtime.InteropServices;

namespace Ml2Rec.Native
{
    /// <summary>The native core's C ABI. Only available in Android players.</summary>
    public static unsafe class NativeMethods
    {
        const string Lib = "ml2rec";

#if UNITY_ANDROID && !UNITY_EDITOR
        public const bool Available = true;
#else
        public const bool Available = false;
#endif

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern uint ml2rec_abi_version();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr ml2rec_version_string();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr ml2rec_last_error();
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern uint ml2rec_struct_size(uint structId);
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern uint ml2rec_struct_offset(uint structId, uint field);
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
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_session_skip_stream(IntPtr session, [MarshalAs(UnmanagedType.LPUTF8Str)] string stream, [MarshalAs(UnmanagedType.LPUTF8Str)] string permission);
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
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int ml2rec_app_stream_write(IntPtr session, int stream, long tNs, void* data, uint size);

        public static string LastError() => Marshal.PtrToStringAnsi(ml2rec_last_error()) ?? "";

        /// <summary>
        /// Compares the ABI version, and every mirrored struct's size and field offsets, with the native library's, before
        /// any other call. Returns the first mismatch, or null.
        /// </summary>
        public static string CheckAbi() => CheckAbi(ml2rec_abi_version, ml2rec_struct_size, ml2rec_struct_offset);

        internal const uint AbiVersion = 16;

        // The mirrors, by the core's struct id.
        static readonly (uint Id, Type Type)[] Mirrors =
        {
            (4, typeof(FrameInput)), (5, typeof(StreamStats)), (6, typeof(XrHandles)), (7, typeof(Health)),
            (8, typeof(NativeGazeSample)), (9, typeof(NativeLiveFrame)), (10, typeof(LiveFrameStats)), (11, typeof(DeviceStatus)),
        };

        internal static string CheckAbi(Func<uint> version, Func<uint, uint> size, Func<uint, uint, uint> offset)
        {
            if (version() != AbiVersion) return $"ABI version {version()}, expected {AbiVersion}";
            foreach (var (id, type) in Mirrors)
            {
                uint native = size(id);
                if (native != Marshal.SizeOf(type)) return $"{type.Name}: C# {Marshal.SizeOf(type)} bytes, native {native}";
                // Declared in the same order as the core's, so the field numbers match.
                System.Reflection.FieldInfo[] fields = type.GetFields(System.Reflection.BindingFlags.Instance |
                                                                      System.Reflection.BindingFlags.Public |
                                                                      System.Reflection.BindingFlags.NonPublic);
                for (uint i = 0; i < fields.Length; ++i)
                {
                    uint mine = (uint)Marshal.OffsetOf(type, fields[i].Name), theirs = offset(id, i);
                    if (mine != theirs) return $"{type.Name}.{fields[i].Name}: C# at byte {mine}, native at {theirs}";
                }
                if (offset(id, (uint)fields.Length) != uint.MaxValue) return $"{type.Name}: the native struct has more fields";
            }
            return null;
        }
    }
}
