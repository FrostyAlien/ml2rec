using System;
using System.Collections.Generic;

namespace Ml2Rec.Samples
{
    /// <summary>Something about a recording that the wearer should see, and its lamp.</summary>
    public readonly struct Problem
    {
        public readonly Lamp Lamp;
        public readonly string Text;

        public Problem(Lamp lamp, string text)
        {
            Lamp = lamp;
            Text = text;
        }
    }

    /// <summary>
    /// What is wrong with a recording, worst first: what needs the wearer's notice, not what is normal in a recording,
    /// such as a sample dropped now and then. While recording, the chip and the panel show only this. Where it is known
    /// what comes next, the text says so: a lost stream may come back, a failed one stays off, and the recorder stops
    /// itself before the storage runs out (native Session::onDeviceStatus).
    /// </summary>
    public static class Problems
    {
        /// <summary>
        /// Android's thermal status from which the headset is hot (severe, from which Android says throttling largely
        /// affects the device) and too hot (critical). The recorder warns in the file from moderate and goes on at emergency.
        /// </summary>
        public const int Hot = 3, TooHot = 4;

        /// <summary>
        /// A stream is dropping, rather than dropping a sample now and then, once it has dropped at least this share of
        /// its samples in about the last minute, and at least DroppingLeast of them.
        /// </summary>
        public const double DroppingShare = 0.01;

        public const double DroppingLeast = 5;

        /// <summary>
        /// A stream still waiting for its first sample this long after the start has not started. The recorder calls the
        /// streams it reads itself late sooner (StreamState.Late); this catches the ones the app writes. A camera that a
        /// resume reopened and that has waited this long since has not come back.
        /// </summary>
        public const double StartSeconds = 10;

        /// <summary>Free storage that is low: the recorder warns below 512 MB and stops below 128 MB.</summary>
        public const long LowStorageBytes = 512L << 20;

        /// <summary>Storage that fills within this many seconds at the rate written is low too.</summary>
        public const double LowStorageSeconds = 15 * 60;

        /// <summary>Whether a stream that dropped and wrote so many samples lately is dropping, not just now and then.</summary>
        public static bool Dropping(double dropped, double written) =>
            dropped >= DroppingLeast && dropped >= DroppingShare * (dropped + written);

        /// <summary>Whether a stream in this state waits for a sample: its first, or its first after a resume reopened it.</summary>
        public static bool Waits(StreamState state) => state == StreamState.Waiting || state == StreamState.Late;

        /// <summary>
        /// Fills found with the problems, the red ones first, and returns how many streams have none. droppedLastMinute
        /// and writtenLastMinute hold what each stream dropped and wrote in about the last minute, and recordedSeconds is
        /// how long the recording has run; health and device are null when not known. starting is how many streams wait
        /// for their first sample, as they do for a while after the start.
        /// </summary>
        public static int Find(IReadOnlyList<string> labels, IReadOnlyList<StreamStats> stats, IReadOnlyList<double> droppedLastMinute,
            IReadOnlyList<double> writtenLastMinute, double recordedSeconds, Health? health, bool fileFailed, DeviceStatus? device,
            double bytesPerSecond, List<Problem> found, out int starting)
        {
            found.Clear();
            int red = 0, ok = 0;
            starting = 0;

            void Add(Lamp lamp, string text)
            {
                if (lamp == Lamp.Red) found.Insert(red++, new Problem(lamp, text));
                else found.Add(new Problem(lamp, text));
            }

            if (fileFailed || health?.FileFailed == true) Add(Lamp.Red, "The file cannot be written: nothing more is recorded");
            for (int i = 0; i < stats.Count; ++i)
            {
                switch (stats[i].State)
                {
                    case StreamState.Failed:
                        Add(Lamp.Red, labels[i] + " failed and stays off");
                        break;
                    case StreamState.Lost:
                        Add(Lamp.Orange, labels[i] + " lost: no samples for 2 s or more; it may come back");
                        break;
                    case StreamState.Waiting:
                        if (recordedSeconds >= StartSeconds) Add(Lamp.Orange, labels[i] + " has not started");
                        else ++starting;
                        break;
                    case StreamState.Late:
                        Add(Lamp.Orange, labels[i] + " has not started");
                        break;
                    case StreamState.Unavailable:
                        Add(Lamp.Orange, labels[i] + " is not recorded: declare and grant its permission");
                        break;
                    case StreamState.Running:
                        double dropped = droppedLastMinute[i], share = dropped / (dropped + writtenLastMinute[i]);
                        if (Dropping(dropped, writtenLastMinute[i]))
                            Add(Lamp.Orange, FormattableString.Invariant($"{labels[i]} dropped {share * 100:F0}% of its samples in the last minute"));
                        else
                            ++ok;
                        break;
                }
            }
            // A writer that falls behind and catches up is normal; Details shows how far behind it is.
            if (health is Health h && h.WriterLimitBytes > 0 && h.WriterBacklogBytes >= h.WriterLimitBytes)
                Add(Lamp.Red, "The writer is behind: video is dropped until it catches up");
            if (health?.SyncFailed == true) Add(Lamp.Orange, "A sync to the disk failed: a power cut may lose data");
            if (device is DeviceStatus d)
            {
                if (d.ThermalStatus >= Hot)
                {
                    bool tooHot = d.ThermalStatus >= TooHot;
                    string hot = (tooHot ? "The headset is too hot (" : "The headset is hot (") + Readout.Thermal(d.ThermalStatus) + ")";
                    Add(tooHot ? Lamp.Red : Lamp.Orange, hot + "; the recording goes on");
                }
                double left = Readout.SecondsLeft(d.FreeStorageBytes, bytesPerSecond);
                if (d.FreeStorageBytes >= 0 && d.FreeStorageBytes < LowStorageBytes)
                    Add(Lamp.Orange, Readout.Size(d.FreeStorageBytes) + " of storage left; the recording stops itself before it runs out");
                else if (left < LowStorageSeconds)
                    Add(Lamp.Orange, "The storage is full in " + Readout.Span(left) + "; the recording stops itself before then");
            }
            return ok;
        }

        /// <summary>The line under the problems: "19 streams OK", "18 other streams OK, 1 starting".</summary>
        public static string Summary(int ok, int starting, bool problems)
        {
            string streams = ok == 1 ? "stream" : "streams";
            string line = problems ? $"{ok} other {streams} OK" : $"{ok} {streams} OK";
            return starting > 0 ? $"{line}, {starting} starting" : line;
        }

        /// <summary>
        /// How a finished recording went, from its streams' counters at its end: red when the file could not be written to
        /// its end or a stream failed; orange when a stream never started (Late or Waiting with no frames written), was not
        /// recorded for a missing permission (Unavailable), gave nothing for StartSeconds or more after a resume reopened it
        /// (Waiting with frames written: native VideoPipeline::reopenLostCamera) or dropped more than now and then over the whole
        /// recording (Dropping); else green, with how many samples were dropped in all. Names the worst, and how many more had problems. waitingSince holds when each
        /// stream began to wait, and endedAt when the recording ended, on one clock in seconds.
        /// </summary>
        public static Problem Verdict(IReadOnlyList<string> labels, IReadOnlyList<StreamStats> stats, bool fileFailed,
            IReadOnlyList<double> waitingSince, double endedAt)
        {
            // Once a write fails, every stream fails with it (Recorder.FileFailed): that is one problem.
            if (fileFailed) return new Problem(Lamp.Red, "The file could not be written to its end");
            int failed = 0, unstarted = 0, unavailable = 0, silent = 0, dropping = 0;
            int worstFailed = 0, worstUnstarted = 0, worstUnavailable = 0, worstSilent = 0, worstDropping = 0;
            double worstShare = 0;
            ulong dropped = 0;
            for (int i = 0; i < stats.Count; ++i)
            {
                StreamStats s = stats[i];
                dropped += s.FramesDropped;
                if (s.State == StreamState.Failed)
                {
                    if (failed++ == 0) worstFailed = i;
                }
                else if (s.State == StreamState.Unavailable)
                {
                    if (unavailable++ == 0) worstUnavailable = i;
                }
                else if (Waits(s.State) && s.FramesWritten == 0)
                {
                    if (unstarted++ == 0) worstUnstarted = i;
                }
                else if (Waits(s.State) && endedAt - waitingSince[i] >= StartSeconds)
                {
                    if (silent++ == 0) worstSilent = i;
                }
                else if (Dropping(s.FramesDropped, s.FramesWritten))
                {
                    double share = (double)s.FramesDropped / (s.FramesDropped + s.FramesWritten);
                    if (dropping++ == 0 || share > worstShare)
                    {
                        worstShare = share;
                        worstDropping = i;
                    }
                }
            }
            int more = failed + unstarted + unavailable + silent + dropping - 1;
            string others = more <= 0 ? "" : more == 1 ? ", and 1 more stream had problems" : $", and {more} more streams had problems";
            if (failed > 1 && failed == stats.Count) return new Problem(Lamp.Red, $"All {failed} streams failed");
            if (failed > 0) return new Problem(Lamp.Red, labels[worstFailed] + " failed" + others);
            if (unstarted > 0) return new Problem(Lamp.Orange, labels[worstUnstarted] + " never started" + others);
            if (unavailable > 0) return new Problem(Lamp.Orange, labels[worstUnavailable] + " was not recorded" + others);
            if (silent > 0) return new Problem(Lamp.Orange, labels[worstSilent] + " gave no samples after it reopened" + others);
            if (dropping > 0)
            {
                string share = FormattableString.Invariant($"{worstShare * 100:F0}%");
                return new Problem(Lamp.Orange, $"{labels[worstDropping]} dropped {share} of its samples{others}");
            }
            string ok = stats.Count == 1 ? "1 stream OK" : $"{stats.Count} streams OK";
            if (dropped == 0) return new Problem(Lamp.Green, ok + ", none dropped");
            return new Problem(Lamp.Green, FormattableString.Invariant($"{ok}, {dropped} {(dropped == 1 ? "sample" : "samples")} dropped in all"));
        }
    }
}
