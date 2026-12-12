using UnityEngine;

namespace Ml2Rec.Samples
{
    /// <summary>Free storage before a recording: Recorder.TryGetDeviceStatus tells it only while one runs.</summary>
    public static class Storage
    {
        /// <summary>The bytes free to the app where path is, from Android's StatFs; -1 in the editor or when unknown.</summary>
        public static long FreeBytes(string path)
        {
#if UNITY_ANDROID && !UNITY_EDITOR
            try
            {
                using (var stat = new AndroidJavaObject("android.os.StatFs", path))
                    return stat.Call<long>("getAvailableBytes");
            }
            catch (AndroidJavaException e)
            {
                Debug.LogWarning("[ml2rec sample] StatFs: " + e.Message);
                return -1;
            }
#else
            return -1;
#endif
        }
    }
}
