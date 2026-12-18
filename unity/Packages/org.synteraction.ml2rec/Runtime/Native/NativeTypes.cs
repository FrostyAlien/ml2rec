// Mirrors of the structs in native/include/ml2rec/ml2rec.h. Field order, types and padding are
// part of the ABI; NativeMethods.CheckAbi() compares every size with the native library's.
using System;
using System.Runtime.InteropServices;

namespace Ml2Rec.Native
{

    [StructLayout(LayoutKind.Sequential)]
    public struct FrameInput
    {
        public long UnityFrameCount;
        public double UnityRealtimeS;
        public float UnityDeltaTimeS;
        public float CpuMainThreadMs;
        public float CpuRenderThreadMs;
        public float GpuFrameMs;
        public float MainThreadCaptureMs;
        public uint Reserved0;
        public long GcAllocatedBytes;
    }

    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct NativeGazeSample
    {
        public long TNs;
        public fixed float OriginInHeadM[3];
        public fixed float DirectionInHead[3];
        public fixed float OriginInWorldM[3];
        public fixed float DirectionInWorld[3];
        public fixed float Openness[2];
        public fixed float PupilDiameter[2];
        public uint Flags;
        public uint Confidence;
    }

    /// <summary>Capture and live dimensions, as ml2rec_live_camera_config.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NativeLiveCameraConfig
    {
        public uint Width;
        public uint Height;
        public float Fps;
        public uint LiveWidth;
        public uint LiveHeight;
        public uint IntervalFrames;
    }

    /// <summary>A leased live frame, as ml2rec_live_frame. Poses are in OpenXR's axes, NaN where unknown.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct NativeLiveFrame
    {
        public long TNs;
        public long RawCaptureTimeNs;
        public long CaptureMlTimeNs;
        public long ArrivalTNs;
        public ulong FrameNumber;
        public ulong Lease;
        public byte* Data;
        public uint Width;
        public uint Height;
        public uint CaptureTimeSource;
        public uint IntrinsicsValid;
        /// <summary>width, height, fx, fy, cx, cy, fov_deg, k1, k2, p1, p2, k3.</summary>
        public fixed float Intrinsics[12];
        public double ExposureS;
        public double Gain;
        public uint PoseValid;
        public uint Reserved0;
        public fixed float TMlworldCameraTxyzM[3];
        public fixed float TMlworldCameraQxyzw[4];
        public fixed float TWorldHeadTxyzM[3];
        public fixed float TWorldHeadQxyzw[4];
        public fixed float TMlworldHeadTxyzM[3];
        public fixed float TMlworldHeadQxyzw[4];
        public fixed float TWorldCameraTxyzM[3];
        public fixed float TWorldCameraQxyzw[4];
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct XrHandles
    {
        public ulong Instance;
        public ulong Session;
        public ulong AppSpace;
        public ulong Reserved;
    }
}
