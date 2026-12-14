using System;
using System.Text;

namespace Ml2Rec.DeviceTest
{
    // Only Unity's subscriber contributes. A raw saver can acquire the same frame independently.
    sealed class LiveTiming
    {
        sealed class Histogram
        {
            readonly int[] bins = new int[4096];
            readonly long widthNs;
            int count;
            long maxNs;

            internal Histogram(long widthNs) => this.widthNs = widthNs;

            internal void Add(long ns)
            {
                ++count;
                maxNs = Math.Max(maxNs, ns);
                ++bins[Math.Min(ns / widthNs, bins.Length - 1)];
            }

            string Percentile(int percent)
            {
                long rank = (count * (long)percent + 99) / 100;
                for (int i = 0; i < bins.Length - 1; ++i)
                {
                    rank -= bins[i];
                    if (rank <= 0) return $"{(i + 1) * widthNs * 1e-6:F3}";
                }
                return $">={(bins.Length - 1) * widthNs * 1e-6:F3}";
            }

            internal void Append(StringBuilder sb, string label)
            {
                if (count == 0) return;
                sb.AppendLine($"live {label} ms: n {count} p50 {Percentile(50)} p99 {Percentile(99)} max {maxNs * 1e-6:F3}");
            }
        }

        readonly Histogram acquire = new Histogram(1000);
        readonly Histogram age = new Histogram(100000);
        readonly Histogram interval = new Histogram(100000);
        int missed, fresh, invalidAge;
        long lastRawNs, lastFreshNs, lastPollNs;
        internal int Taken { get; private set; }

        internal void Observe(long startNs, long endNs, bool acquired, long rawNs, long captureNs)
        {
            lastPollNs = endNs;
            acquire.Add(endNs - startNs);
            if (!acquired)
            {
                ++missed;
                return;
            }
            ++Taken;
            if (fresh > 0 && rawNs == lastRawNs) return;
            if (fresh > 0) interval.Add(endNs - lastFreshNs);
            ++fresh;
            lastRawNs = rawNs;
            lastFreshNs = endNs;
            if (captureNs > 0 && captureNs <= endNs) age.Add(endNs - captureNs);
            else ++invalidAge;
        }

        internal void Append(StringBuilder sb)
        {
            sb.AppendLine($"live reads: fresh {fresh} repeat {Taken - fresh} unavailable {missed} invalid age {invalidAge}");
            if (fresh > 0) sb.AppendLine($"live time since last new frame ms: {(lastPollNs - lastFreshNs) * 1e-6:F3}");
            acquire.Append(sb, "acquire");
            age.Append(sb, "first read age");
            interval.Append(sb, "new frame interval");
        }
    }
}
