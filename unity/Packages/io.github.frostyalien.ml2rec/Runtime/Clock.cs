using Ml2Rec.Native;

namespace Ml2Rec
{
    /// <summary>The recording's clock: CLOCK_MONOTONIC in nanoseconds.</summary>
    public static class Clock
    {
        /// <summary>Now. It reads the native library, which only a Magic Leap 2 player has.</summary>
        public static long NowNs => NativeMethods.ml2rec_clock_monotonic_ns();

        /// <summary>When the frame being made will be shown, or 0 if not known, which Recorder.Mark reads as now.</summary>
        public static long PredictedDisplayTimeNs
        {
            get
            {
                NativeMethods.ml2rec_xr_predicted_display_time(out _, out long tNs);
                return tNs;
            }
        }
    }
}
