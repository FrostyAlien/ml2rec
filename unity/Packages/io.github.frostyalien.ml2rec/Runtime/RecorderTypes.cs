// What the recorder reports to the app: status codes, stream state and counters, the writer's health,
// live frame counts. The structs mirror native/include/ml2rec/ml2rec.h: field order, types and padding
// are part of the ABI, and NativeMethods.CheckAbi() compares every size and field offset with the native library's.
using System;
using System.Runtime.InteropServices;

namespace Ml2Rec
{
    /// <summary>What a native call returned, as ml2rec_status.</summary>
    public enum Status
    {
        Ok = 0,
        /// <summary>An argument or a configuration value is out of its limits.</summary>
        InvalidArg = -1,
        /// <summary>Not now: not recording, already started, or another recording runs.</summary>
        State = -2,
        /// <summary>A write to the file, a sync of it or a deletion failed.</summary>
        IO = -3,
        /// <summary>The device or the configuration lacks what the call needs; the session goes on.</summary>
        Unsupported = -4,
        /// <summary>A camera, encoder or sensor did not open, or failed.</summary>
        Device = -5,
        /// <summary>Something failed in the core that should not; the exception's message says what.</summary>
        Internal = -6,
        /// <summary>No room: what was offered is dropped and counted in its stream's stats.</summary>
        Full = -7,
        /// <summary>Free storage ran out: capture has stopped, and the recording ends.</summary>
        NoSpace = -8,
        /// <summary>A stop's 10 s bound on the file's close passed: the file is still closing.</summary>
        Closing = -9,
    }

    /// <summary>Where a stream is, in StreamStats.State.</summary>
    public enum StreamState : uint
    {
        /// <summary>Not started, or stopped without a problem.</summary>
        Idle = 0,
        /// <summary>Giving samples.</summary>
        Running = 1,
        /// <summary>
        /// Its source failed, as StreamStats.Reason says. Stays so, but for a lost camera, which the next resume reopens,
        /// and an OpenXR source in a new OpenXR session. Also, with Reason None, when the file failed or a stop could not
        /// write all it held.
        /// </summary>
        Failed = 2,
        /// <summary>Gave samples, but none for the larger of 2 s and 3 periods. May come back. Never for event streams or
        /// device_status.</summary>
        Lost = 3,
        /// <summary>Its source is opening, or ready with no sample yet.</summary>
        Waiting = 4,
        /// <summary>
        /// Still no sample, 10 s after its source began to open for a camera, 5 s for a caller's video, the larger of 2 s
        /// and 3 periods for the rest, as with a device in use. The events stream says "first_sample_late". The first
        /// sample may still come, and then it runs. Event streams, app streams, device_status and those the recorder writes
        /// itself are never late.
        /// </summary>
        Late = 5,
        /// <summary>
        /// Skipped at the start, because a permission it needs is missing (StreamStats.Reason). The recording goes on
        /// without it; it stays so.
        /// </summary>
        Unavailable = 6,
    }

    /// <summary>Why a stream is Unavailable or Failed: ml2rec_source_reason.</summary>
    public enum SourceReason : uint
    {
        None = 0,
        /// <summary>Skipped: a permission it needs is missing.</summary>
        PermissionMissing = 1,
        /// <summary>The runtime or the device reported an error.</summary>
        Error = 2,
    }

    /// <summary>A stream's counters since the start, from Recorder.GetStats. Counts are samples, not records.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct StreamStats
    {
        /// <summary>Samples the source offered.</summary>
        public ulong FramesIn;
        /// <summary>Samples handed to the file's writer, which writes them about 2 s later.</summary>
        public ulong FramesWritten;
        /// <summary>Samples dropped anywhere: no input buffer, no capture metadata, the writer's backlog.</summary>
        public ulong FramesDropped;
        /// <summary>The records' contents, before compression.</summary>
        public ulong BytesWritten;
        /// <summary>The newest sample's time, on Clock's clock.</summary>
        public long LastTNs;
        /// <summary>Times that a sample came much later than the stream's rate says.</summary>
        public ulong Gaps;
        /// <summary>Samples written per second, over the last second.</summary>
        public float RateHz;
        public StreamState State;
        /// <summary>Video frames written before their poses were looked up; 0 for other streams.</summary>
        public ulong FramesWithoutPoses;
        /// <summary>Video frames dropped before encoding because no encoder input buffer was free (included in FramesDropped); 0 for other streams.</summary>
        public ulong FramesInputBusy;
        /// <summary>Why the stream is Unavailable or Failed; None otherwise, and when the file failed, not the source.</summary>
        public SourceReason Reason;
        uint reserved;
    }

    /// <summary>The file's writer, from Recorder.TryGetHealth, about once a second.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct Health
    {
        /// <summary>Bytes due to be written and not written yet.</summary>
        public ulong WriterBacklogBytes;
        /// <summary>From here on video is dropped.</summary>
        public ulong WriterLimitBytes;
        // uint32_t in ml2rec_health: a bool field would not be blittable.
        uint fileFailed;
        uint syncFailed;
        uint storageLow;
        uint reserved;

        /// <summary>True once a write has failed: see Recorder.FileFailed.</summary>
        public bool FileFailed
        {
            get => fileFailed != 0;
            set => fileFailed = value ? 1u : 0u;
        }

        /// <summary>True once a sync to the disk has failed: a power cut may lose data.</summary>
        public bool SyncFailed
        {
            get => syncFailed != 0;
            set => syncFailed = value ? 1u : 0u;
        }

        /// <summary>True once free storage fell under 128 MiB and ended capture.</summary>
        public bool StorageLow
        {
            get => storageLow != 0;
            set => storageLow = value ? 1u : 0u;
        }
    }

    /// <summary>
    /// What the device said last, from Recorder.TryGetDeviceStatus; the device_status stream reads it every 5 s.
    /// NaN or -1 where the device did not say.
    /// </summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct DeviceStatus
    {
        /// <summary>When it was read, on CLOCK_MONOTONIC.</summary>
        public long TNs;
        /// <summary>Free bytes where the file is.</summary>
        public long FreeStorageBytes;
        /// <summary>From 0 to 100.</summary>
        public float BatteryPercent;
        /// <summary>In degrees Celsius.</summary>
        public float BatteryTemperatureDegC;
        /// <summary>Android's BatteryManager: 0 not plugged in, 1 a charger, 2 USB.</summary>
        public int Plugged;
        /// <summary>Android's PowerManager thermal status: 0 none, 1 light, 2 moderate, 3 severe, 4 critical, 5 emergency, 6 shutdown.</summary>
        public int ThermalStatus;
    }

    /// <summary>What became of the live frames since the start, from Recorder.TryGetLiveFrameStats.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct LiveFrameStats
    {
        /// <summary>Frames the reader gave.</summary>
        public ulong FramesIn;
        /// <summary>Copied, with their capture time, for the app.</summary>
        public ulong FramesPublished;
        /// <summary>Not copied: the app held every other slot.</summary>
        public ulong FramesSkipped;
        /// <summary>Copied, but no capture result came for them.</summary>
        public ulong FramesUnmatched;
        /// <summary>Rejected: bad dimensions, strides or plane lengths.</summary>
        public ulong FramesInvalid;
        uint readerFailed, reserved;
        /// <summary>
        /// The reader broke or did not open, and no new frame comes: TryAcquireLatestFrame returns false. A resume after
        /// a pause opens it again.
        /// </summary>
        public bool ReaderFailed => readerFailed != 0;
    }
}
