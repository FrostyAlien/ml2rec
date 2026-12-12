using System;
using System.Collections.Generic;
using UnityEngine.Android;

namespace Ml2Rec
{
    /// <summary>Requests the runtime permissions the configured streams need.</summary>
    public static class Permissions
    {
        /// <summary>For rgb_cv and rgb_mr.</summary>
        public const string Camera = "android.permission.CAMERA";
        /// <summary>For eye_gaze and gaze_behavior.</summary>
        public const string EyeTracking = "com.magicleap.permission.EYE_TRACKING";
        /// <summary>For the pupil diameter in eye_gaze.</summary>
        public const string PupilSize = "com.magicleap.permission.PUPIL_SIZE";

        /// <summary>
        /// Asks for every missing permission, then calls done once with the ones granted. wanted: for example
        /// ResolvedConfig.Permissions. After a prompt, done runs on Android's thread, not Unity's main thread;
        /// with nothing missing, it runs at once on the caller's.
        /// </summary>
        public static void Request(string[] wanted, Action<HashSet<string>> done)
        {
            var granted = new HashSet<string>();
            var missing = new List<string>();
            foreach (string p in wanted)
            {
                if (Permission.HasUserAuthorizedPermission(p)) granted.Add(p);
                else missing.Add(p);
            }
            if (missing.Count == 0)
            {
                done(granted);
                return;
            }
            int pending = missing.Count;
            var callbacks = new PermissionCallbacks();
            void Answer(string p, bool ok)
            {
                if (ok) granted.Add(p);
                if (--pending == 0) done(granted);
            }
            callbacks.PermissionGranted += p => Answer(p, true);
            callbacks.PermissionDenied += p => Answer(p, false);
            callbacks.PermissionDeniedAndDontAskAgain += p => Answer(p, false);
            Permission.RequestUserPermissions(missing.ToArray(), callbacks);
        }
    }
}
