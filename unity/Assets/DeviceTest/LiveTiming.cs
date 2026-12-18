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
            long minNs = long.MaxValue, maxNs;

            internal Histogram(long widthNs) => this.widthNs = widthNs;

            internal void Add(long ns)
            {
                ++count;
                minNs = Math.Min(minNs, ns);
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
                sb.AppendLine($"live {label} ms: n {count} min {minNs * 1e-6:F3} p50 {Percentile(50)} p95 {Percentile(95)} p99 {Percentile(99)} max {maxNs * 1e-6:F3}");
            }
        }

        readonly Histogram acquire = new Histogram(1000);
        readonly Histogram age = new Histogram(100000);
        readonly Histogram interval = new Histogram(100000);
        readonly Histogram arrival = new Histogram(100000);
        readonly Histogram read = new Histogram(100000);
        readonly (ulong advance, long pollNs)[] gapSamples = new (ulong, long)[8];
        readonly ulong step, periodNs;
        ulong lastNumber, firstNumber;
        int missed, invalidAge, invalidArrival;
        long lastRawNs, lastFreshNs, lastPollNs, lastAcquiredNs;
        bool releasedHold;
        internal int Fresh { get; private set; }
        internal int Gaps { get; private set; }
        internal int PollGaps { get; private set; }
        internal int Resets { get; private set; }
        internal int HoldGaps { get; private set; }
        internal int UnexplainedGaps => Gaps - HoldGaps;
        internal int Taken { get; private set; }

        internal LiveTiming(int intervalFrames, int fps)
        {
            step = (ulong)intervalFrames;
            periodNs = step * 1_000_000_000UL / (ulong)fps;
        }

        internal void ReleasedHold() => releasedHold = true;

        internal void Observe(long startNs, long endNs, bool acquired, long rawNs, long captureNs, long arrivalNs, ulong number)
        {
            lastPollNs = endNs;
            acquire.Add(endNs - startNs);
            if (!acquired)
            {
                ++missed;
                return;
            }
            ++Taken;
            long pollNs = endNs - lastAcquiredNs;
            lastAcquiredNs = endNs;
            if (Fresh > 0 && rawNs == lastRawNs) return;
            if (Fresh == 0) firstNumber = number;
            else
            {
                if (endNs >= lastFreshNs) interval.Add(endNs - lastFreshNs);
                ObserveNumber(number, pollNs);
                releasedHold = false;
            }
            ++Fresh;
            lastNumber = number;
            if (captureNs > 0 && captureNs <= arrivalNs && arrivalNs <= endNs)
            {
                arrival.Add(arrivalNs - captureNs);
                read.Add(endNs - arrivalNs);
            }
            else ++invalidArrival;
            lastRawNs = rawNs;
            lastFreshNs = endNs;
            if (captureNs > 0 && captureNs <= endNs) age.Add(endNs - captureNs);
            else ++invalidAge;
        }

        void ObserveNumber(ulong number, long pollNs)
        {
            if (number <= lastNumber)
            {
                ++Resets;
                return;
            }
            ulong advance = number - lastNumber;
            if (advance == step) return;
            if (releasedHold && advance > step) ++HoldGaps;
            // Allow a quarter period of jitter when a poll spans whole delivery steps.
            else if (advance > step && advance % step == 0 && pollNs >= 0 &&
                     advance / step - 1 <= ((ulong)pollNs + periodNs / 4) / periodNs)
            {
                ++PollGaps;
                return;
            }
            else if (UnexplainedGaps < gapSamples.Length)
                gapSamples[UnexplainedGaps] = (advance, pollNs);
            ++Gaps;
        }

        internal void Append(StringBuilder sb)
        {
            sb.AppendLine($"live reads: fresh {Fresh} repeat {Taken - Fresh} unavailable {missed} invalid age {invalidAge}");
            sb.AppendLine($"live frame_number: first {firstNumber} last {lastNumber} step {step} gaps {Gaps} after hold {HoldGaps} poll gaps {PollGaps} non-increasing {Resets}");
            for (int i = 0; i < Math.Min(UnexplainedGaps, gapSamples.Length); ++i)
                sb.AppendLine($"live unexplained gap: advance {gapSamples[i].advance} pollNs {gapSamples[i].pollNs}");
            sb.AppendLine($"live invalid arrival times: {invalidArrival}");
            arrival.Append(sb, "capture to image arrival");
            read.Append(sb, "image arrival to first read");
            if (Fresh > 0) sb.AppendLine($"live time since last new frame ms: {(lastPollNs - lastFreshNs) * 1e-6:F3}");
            acquire.Append(sb, "acquire");
            age.Append(sb, "first read age");
            interval.Append(sb, "new frame interval");
        }
    }
}
