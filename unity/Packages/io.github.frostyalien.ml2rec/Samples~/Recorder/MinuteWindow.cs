using System;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// Counters seen over time, to tell how much each changed in about the last minute: it keeps a snapshot every few
    /// seconds for a minute. Allocates only when made.
    /// </summary>
    public sealed class MinuteWindow
    {
        readonly double[][] snapshots;
        readonly double[] times;
        readonly double[] latest;
        readonly double interval;
        int newest = -1, count;
        double latestTime;

        public MinuteWindow(int counters, double windowSeconds = 60, double intervalSeconds = 2)
        {
            interval = intervalSeconds;
            int slots = (int)Math.Ceiling(windowSeconds / intervalSeconds) + 1;
            snapshots = new double[slots][];
            for (int i = 0; i < slots; ++i) snapshots[i] = new double[counters];
            times = new double[slots];
            latest = new double[counters];
        }

        public int Counters => latest.Length;

        /// <summary>
        /// Notes the counters now, and keeps them as a snapshot when the interval has passed since the last one.
        /// Returns true when it kept one.
        /// </summary>
        public bool Add(double nowSeconds, double[] values)
        {
            Array.Copy(values, latest, latest.Length);
            latestTime = nowSeconds;
            if (newest >= 0 && nowSeconds - times[newest] < interval) return false;
            newest = (newest + 1) % times.Length;
            Array.Copy(values, snapshots[newest], latest.Length);
            times[newest] = nowSeconds;
            if (count < times.Length) ++count;
            return true;
        }

        /// <summary>Forgets every value noted.</summary>
        public void Clear()
        {
            newest = -1;
            count = 0;
        }

        int Oldest => (newest - count + 1 + times.Length) % times.Length;
        int BeforeNewest => (newest - 1 + times.Length) % times.Length;

        /// <summary>How much a counter changed from the oldest snapshot to the last values noted; 0 before any.</summary>
        public double Change(int counter) => count == 0 ? 0 : latest[counter] - snapshots[Oldest][counter];

        /// <summary>The seconds that Change is over.</summary>
        public double Seconds => count == 0 ? 0 : latestTime - times[Oldest];

        /// <summary>How much a counter changed between the last two snapshots; 0 before there are two.</summary>
        public double LastStep(int counter) => count < 2 ? 0 : snapshots[newest][counter] - snapshots[BeforeNewest][counter];

        /// <summary>The seconds between the last two snapshots.</summary>
        public double LastStepSeconds => count < 2 ? 0 : times[newest] - times[BeforeNewest];
    }
}
