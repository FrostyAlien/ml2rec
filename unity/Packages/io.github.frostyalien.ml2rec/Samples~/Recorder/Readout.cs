using System;

namespace Ml2Rec.Samples
{
    /// <summary>How the panel writes times, sizes and rates.</summary>
    public static class Readout
    {
        const double Megabyte = 1024 * 1024;

        /// <summary>How long a recording ran, in words: "45 s", "12 min 4 s", or "1 h 4 min" from an hour.</summary>
        public static string Duration(double seconds)
        {
            int s = Math.Max(0, (int)seconds);
            if (s < 60) return FormattableString.Invariant($"{s} s");
            return s < 3600
                ? FormattableString.Invariant($"{s / 60} min {s % 60} s")
                : FormattableString.Invariant($"{s / 3600} h {s / 60 % 60} min");
        }

        /// <summary>A size in MB, or in GB with one decimal from 1000 MB.</summary>
        public static string Size(double bytes)
        {
            double megabytes = bytes / Megabyte;
            return megabytes >= 1000
                ? FormattableString.Invariant($"{megabytes / 1024:F1} GB")
                : FormattableString.Invariant($"{megabytes:F0} MB");
        }

        public static string Rate(double bytesPerSecond) => FormattableString.Invariant($"{bytesPerSecond / Megabyte:F1} MB/s");

        public static string PerHour(double bytesPerSecond) => FormattableString.Invariant($"about {bytesPerSecond * 3600 / Megabyte / 1024:F1} GB an hour");

        /// <summary>A long time, roughly: "3 h 10 min", "45 min" or "under a minute".</summary>
        public static string Span(double seconds)
        {
            if (seconds < 60) return "under a minute";
            int minutes = (int)(seconds / 60);
            return minutes >= 60
                ? FormattableString.Invariant($"{minutes / 60} h {minutes % 60} min")
                : FormattableString.Invariant($"{minutes} min");
        }

        /// <summary>Android's thermal status, as PowerManager names it; "unknown" for -1.</summary>
        public static string Thermal(int status)
        {
            switch (status)
            {
                case 0: return "none";
                case 1: return "light";
                case 2: return "moderate";
                case 3: return "severe";
                case 4: return "critical";
                case 5: return "emergency";
                case 6: return "shutdown";
                default: return "unknown";
            }
        }

        /// <summary>How long the free storage lasts at a rate; infinity when nothing is written, NaN when unknown.</summary>
        public static double SecondsLeft(long freeBytes, double bytesPerSecond)
        {
            if (freeBytes < 0) return double.NaN;
            return bytesPerSecond > 0 ? freeBytes / bytesPerSecond : double.PositiveInfinity;
        }

        /// <summary>"a", "a and b", "a, b and c".</summary>
        public static string List(string[] items)
        {
            if (items.Length == 0) return "";
            if (items.Length == 1) return items[0];
            return string.Join(", ", items, 0, items.Length - 1) + " and " + items[items.Length - 1];
        }
    }
}
