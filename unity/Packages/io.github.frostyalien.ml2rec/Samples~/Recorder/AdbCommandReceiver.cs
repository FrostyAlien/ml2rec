using UnityEngine;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// Takes the commands sent over adb with <c>am broadcast</c>, which Plugins/Android/CommandReceiver.java keeps. A
    /// broadcast reaches the running app without pausing it; a second <c>am start</c> would pause it, and a pause is a gap
    /// in the recording.
    /// </summary>
    public static class AdbCommandReceiver
    {
#if UNITY_ANDROID && !UNITY_EDITOR
        static AndroidJavaClass receiver;
#endif

        /// <summary>Starts listening. Once, before the first TryTake.</summary>
        public static void Listen()
        {
#if UNITY_ANDROID && !UNITY_EDITOR
            if (receiver != null) return;
            receiver = new AndroidJavaClass("io.github.frostyalien.ml2rec.samples.CommandReceiver");
            using (var player = new AndroidJavaClass("com.unity3d.player.UnityPlayer"))
            using (AndroidJavaObject activity = player.GetStatic<AndroidJavaObject>("currentActivity"))
                receiver.CallStatic("register", activity);
#endif
        }

        /// <summary>
        /// The oldest command not taken yet. False when there is none; error says why a command could not be read.
        /// </summary>
        public static bool TryTake(out AdbCommand command, out string error)
        {
            command = default;
            error = null;
#if UNITY_ANDROID && !UNITY_EDITOR
            if (receiver == null) return false;
            using (AndroidJavaObject extras = receiver.CallStatic<AndroidJavaObject>("next"))
            {
                if (extras == null) return false;
                return AdbCommand.TryParse(key => extras.Call<string>("getString", key), out command, out error);
            }
#else
            return false;
#endif
        }
    }
}
