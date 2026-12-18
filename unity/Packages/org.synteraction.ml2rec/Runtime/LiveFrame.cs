using System;
using Ml2Rec.Native;
using Unity.Collections;
using Unity.Collections.LowLevel.Unsafe;
using UnityEngine;

namespace Ml2Rec
{
    internal interface ILiveFrameOwner
    {
        bool ReleaseFrame(object token, ulong lease);
    }

    /// <summary>
    /// A leased RGB frame from LiveCamera.TryAcquireLatestFrame or Recorder.TryAcquireLatestFrame. The pixels are the library's
    /// own memory, not a copy: read them, then Dispose the lease to give its slot back. Any thread.
    /// </summary>
    public unsafe struct LiveFrame : IDisposable
    {
        ILiveFrameOwner owner;
        object token;
#if ENABLE_UNITY_COLLECTIONS_CHECKS
        AtomicSafetyHandle safety;
#endif

        /// <summary>The frame as the core gives it: times, intrinsics and poses in OpenXR's axes.</summary>
        public NativeLiveFrame Native;

        /// <summary>The luma, Height rows of Width bytes.</summary>
        public NativeArray<byte>.ReadOnly Y;

        /// <summary>The chroma, Height / 2 rows of Width bytes: U and V in turn (NV12), full range.</summary>
        public NativeArray<byte>.ReadOnly UV;

        /// <summary>Live width in pixels and row stride in bytes. Defaults to the capture width.</summary>
        public int Width => (int)Native.Width;
        /// <summary>Live height in pixels. Defaults to the capture height.</summary>
        public int Height => (int)Native.Height;

        /// <summary>The capture time on Clock's clock, as the recorded frame's: pass it to TryGetGazeAt.</summary>
        public long TNs => Native.TNs;

        /// <summary>Whether CameraPositionInWorld and CameraRotationInWorld are known.</summary>
        public bool CameraPoseValid => !float.IsNaN(Native.TWorldCameraQxyzw[3]);

        /// <summary>
        /// The camera at the exposure in `world`, the recording's OpenXR space, with OpenXR's axes: the
        /// recorded frame's T_world_camera, like GazeSample's world ray. To draw at it, convert with
        /// WorldSpace.TryToUnity.
        /// </summary>
        public Vector3 CameraPositionInWorld
        {
            get
            {
                fixed (float* t = Native.TWorldCameraTxyzM) return Coordinates.Read(t);
            }
        }

        /// <summary>Like CameraPositionInWorld. The camera looks down its -z axis.</summary>
        public Quaternion CameraRotationInWorld
        {
            get
            {
                fixed (float* q = Native.TWorldCameraQxyzw) return new Quaternion(q[0], q[1], q[2], q[3]);
            }
        }

        internal LiveFrame(ILiveFrameOwner owner, object token, in NativeLiveFrame native)
        {
            this.owner = owner;
            this.token = token;
            Native = native;
            int luma = (int)(native.Width * native.Height);
            var y = NativeArrayUnsafeUtility.ConvertExistingDataToNativeArray<byte>(native.Data, luma, Allocator.None);
            var uv = NativeArrayUnsafeUtility.ConvertExistingDataToNativeArray<byte>(native.Data + luma, luma / 2, Allocator.None);
#if ENABLE_UNITY_COLLECTIONS_CHECKS
            safety = AtomicSafetyHandle.Create();
            NativeArrayUnsafeUtility.SetAtomicSafetyHandle(ref y, safety);
            NativeArrayUnsafeUtility.SetAtomicSafetyHandle(ref uv, safety);
#endif
            Y = y.AsReadOnly();
            UV = uv.AsReadOnly();
        }

        /// <summary>Gives the frame back. Its pixels must not be read afterwards. Once per lease.</summary>
        public void Dispose()
        {
            if (owner == null) return;
            bool released = owner.ReleaseFrame(token, Native.Lease);
#if ENABLE_UNITY_COLLECTIONS_CHECKS
            if (released) AtomicSafetyHandle.Release(safety);
#endif
            owner = null;
            token = null;
        }
    }
}
