using System;
using System.Collections.Generic;
using UnityEngine.Android;

namespace Ml2Rec
{
    /// <summary>
    /// The Android permissions the streams need. ml2rec adds none to the app's manifest: the app declares them, in the
    /// Magic Leap SDK's Project Settings &gt; Magic Leap &gt; Permissions or its own manifest, and Project Validation names
    /// the ones a recording config asset needs that the manifest lacks. A stream whose permission is not granted at the
    /// start is skipped: it stays in the file, empty, and says why. Android grants a declared normal permission at
    /// install and never grants an undeclared one, so not granted is all there is to know.
    /// </summary>
    public static class Permissions
    {
        /// <summary>For rgb_cv and rgb_mr. Dangerous: asked at run time.</summary>
        public const string Camera = "android.permission.CAMERA";
        /// <summary>For eye_gaze and gaze_behavior. Dangerous.</summary>
        public const string EyeTracking = "com.magicleap.permission.EYE_TRACKING";
        /// <summary>For the pupil diameter in eye_gaze. Dangerous.</summary>
        public const string PupilSize = "com.magicleap.permission.PUPIL_SIZE";
        /// <summary>For the hands. Normal: granted at install once declared.</summary>
        public const string HandTracking = "com.magicleap.permission.HAND_TRACKING";
        /// <summary>For markers. Normal.</summary>
        public const string MarkerTracking = "com.magicleap.permission.MARKER_TRACKING";
        /// <summary>For the facial expression. Dangerous.</summary>
        public const string FacialExpression = "com.magicleap.permission.FACIAL_EXPRESSION";
        /// <summary>For the scene mesh. Dangerous.</summary>
        public const string SpatialMapping = "com.magicleap.permission.SPATIAL_MAPPING";

        // Whether the app holds a permission. Tests replace it.
        internal static Func<string, bool> IsGranted = Granted;
        // Asks Android for these, then calls back once for each. Tests replace it.
        internal static Action<string[], Action<string, bool>> Ask = AskAndroid;

        /// <summary>
        /// Asks Android for each permission in wanted that the app does not hold, then calls done once with the ones
        /// granted. Android refuses an undeclared one at once, without a prompt. wanted: for example
        /// ResolvedConfig.Permissions. After a prompt, done runs on Android's thread, not Unity's main thread; with
        /// nothing to ask, it runs at once on the caller's.
        /// </summary>
        public static void Request(string[] wanted, Action<HashSet<string>> done)
        {
            var granted = new HashSet<string>();
            var asked = new List<string>();
            foreach (string p in wanted)
            {
                if (granted.Contains(p) || asked.Contains(p)) continue;
                if (IsGranted(p)) granted.Add(p);
                else asked.Add(p);
            }
            if (asked.Count == 0)
            {
                done(granted);
                return;
            }
            int pending = asked.Count;
            var answered = new HashSet<string>();
            var gate = new object();
            Ask(asked.ToArray(), (p, ok) =>
            {
                bool last;
                lock (gate)
                {
                    if (!asked.Contains(p) || !answered.Add(p)) return;
                    if (ok) granted.Add(p);
                    last = --pending == 0;
                }
                if (last) done(granted);
            });
        }

        static void AskAndroid(string[] permissions, Action<string, bool> answer)
        {
            var callbacks = new PermissionCallbacks();
            callbacks.PermissionGranted += p => answer(p, true);
            callbacks.PermissionDenied += p => answer(p, false);
            callbacks.PermissionDeniedAndDontAskAgain += p => answer(p, false);
            Permission.RequestUserPermissions(permissions, callbacks);
        }

        static bool Granted(string permission)
        {
#if UNITY_ANDROID && !UNITY_EDITOR
            return Permission.HasUserAuthorizedPermission(permission);
#else
            return true;
#endif
        }
    }
}
