using System;
using Ml2Rec.Native;
using UnityEngine.XR.OpenXR.Features;
#if UNITY_EDITOR
using UnityEditor;
using UnityEditor.XR.OpenXR.Features;
#endif

namespace Ml2Rec
{
    /// <summary>
    /// Hands the OpenXR runtime over to the native core, so it reads the eye tracker and head pose
    /// without managed copies, and requests the extensions it needs: the UNBOUNDED space that the core
    /// records poses in cannot be made without XR_MSFT_unbounded_reference_space.
    /// </summary>
#if UNITY_EDITOR
    [OpenXRFeature(UiName = "ml2rec recorder",
        BuildTargetGroups = new[] { BuildTargetGroup.Android },
        Company = "ml2rec",
        Desc = "Gives the ml2rec native core access to the eye tracker and head pose.",
        OpenxrExtensionStrings = "XR_ML_eye_tracker XR_ML_user_calibration XR_KHR_convert_timespec_time XR_MSFT_unbounded_reference_space",
        Version = "0.2.0",
        FeatureId = FeatureId)]
#endif
    public sealed class Ml2RecFeature : OpenXRFeature
    {
        /// <summary>The feature's id in the OpenXR settings.</summary>
        public const string FeatureId = "io.github.frostyalien.ml2rec.feature";

        static XrHandles handles;
        // The library is checked once, before the feature makes any other call into it: a mismatched one gets none.
        static readonly Lazy<bool> Native = new Lazy<bool>(() =>
        {
            if (!NativeMethods.Available) return false;
            string mismatch = NativeMethods.CheckAbi();
            if (mismatch != null) UnityEngine.Debug.LogError("ml2rec: the native library does not match the package: " + mismatch);
            return mismatch == null;
        });

        protected override IntPtr HookGetInstanceProcAddr(IntPtr func)
        {
            if (!Native.Value) return func;
            return NativeMethods.ml2rec_xr_hook_get_instance_proc_addr(func);
        }

        protected override bool OnInstanceCreate(ulong xrInstance)
        {
            handles.Instance = xrInstance;
            Push();
            return true;
        }

        protected override void OnSessionCreate(ulong xrSession)
        {
            handles.Session = xrSession;
            Push();
        }

        protected override void OnAppSpaceChange(ulong xrSpace)
        {
            handles.AppSpace = xrSpace;
            Push();
        }

        protected override void OnSessionStateChange(int oldState, int newState)
        {
            XrSessionEvents.Raise(oldState, newState);
        }

        protected override void OnSessionDestroy(ulong xrSession)
        {
            handles.Session = 0;
            handles.AppSpace = 0;
            Push();
        }

        protected override void OnInstanceDestroy(ulong xrInstance)
        {
            // From here on the core calls nothing in the runtime, even if a session is still recording.
            handles = default;
            Push();
        }

        static void Push()
        {
            if (Native.Value) NativeMethods.ml2rec_xr_set_handles(ref handles);
        }
    }

    // Decoupled from OpenXRFeature so callers and EditMode tests can observe state transitions without referencing Unity.XR.OpenXR.
    internal static class XrSessionEvents
    {
        internal static event Action<int, int> Changed;
        internal static void Raise(int oldState, int newState) => Changed?.Invoke(oldState, newState);
    }
}
