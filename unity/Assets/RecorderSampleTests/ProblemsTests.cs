using System.Collections.Generic;
using NUnit.Framework;

namespace Ml2Rec.Samples.Tests
{
    public class ProblemsTests
    {
        const long Megabyte = 1024 * 1024;

        static readonly string[] Labels = { "rgb_mr", "eye_gaze", "head_pose" };

        static StreamStats[] Running() => new[]
        {
            new StreamStats { State = StreamState.Running },
            new StreamStats { State = StreamState.Running },
            new StreamStats { State = StreamState.Running },
        };

        readonly List<Problem> found = new List<Problem>();

        // A minute of a stream at 30 Hz.
        static double[] Written() => new double[] { 1800, 1800, 1800 };

        int Find(StreamStats[] stats, double[] dropped = null, double recordedSeconds = 60, Health? health = null, bool fileFailed = false,
            DeviceStatus? device = null, double bytesPerSecond = 0) =>
            Problems.Find(Labels, stats, dropped ?? new double[stats.Length], Written(), recordedSeconds, health, fileFailed, device, bytesPerSecond,
                found, out _);

        static DeviceStatus Device(int thermal = 1, long freeBytes = 100L << 30) =>
            new DeviceStatus { ThermalStatus = thermal, FreeStorageBytes = freeBytes };

        [Test]
        public void AHealthyRecordingHasNone()
        {
            Assert.AreEqual(3, Find(Running(), health: new Health { WriterLimitBytes = 256 * Megabyte }, device: Device()));
            Assert.IsEmpty(found);
            Assert.AreEqual("3 streams OK", Problems.Summary(3, 0, false));
        }

        [TestCase(4, 100, false)]
        [TestCase(18, 1800, false)]
        [TestCase(19, 1800, true)]
        [TestCase(5, 100, true)]
        public void AStreamIsDroppingFromAPercentOfItsSamplesAndFiveOfThem(double dropped, double written, bool expected)
        {
            Assert.AreEqual(expected, Problems.Dropping(dropped, written));
        }

        [Test]
        public void ASampleDroppedNowAndThenIsNotAProblem()
        {
            Assert.AreEqual(3, Find(Running(), new double[] { 12, 0, 0 }));
            Assert.IsEmpty(found);
        }

        [Test]
        public void AStreamThatIsDroppingIsAProblem()
        {
            Assert.AreEqual(2, Find(Running(), new double[] { 54, 0, 0 }));
            Assert.AreEqual(1, found.Count);
            Assert.AreEqual(Lamp.Orange, found[0].Lamp);
            Assert.AreEqual("rgb_mr dropped 3% of its samples in the last minute", found[0].Text);
            Assert.AreEqual("2 other streams OK", Problems.Summary(2, 0, true));
        }

        [Test]
        public void RedComesFirst()
        {
            StreamStats[] stats = Running();
            stats[0].State = StreamState.Lost;
            stats[2].State = StreamState.Failed;
            Assert.AreEqual(1, Find(stats, fileFailed: true));
            CollectionAssert.AreEqual(new[] { Lamp.Red, Lamp.Red, Lamp.Orange }, new[] { found[0].Lamp, found[1].Lamp, found[2].Lamp });
            StringAssert.StartsWith("The file cannot be written", found[0].Text);
            Assert.AreEqual("head_pose failed and stays off", found[1].Text);
            Assert.AreEqual("rgb_mr lost: no samples for 2 s or more; it may come back", found[2].Text);
        }

        [Test]
        public void StreamsThatWaitForTheirFirstSampleAreStartingNotAProblem()
        {
            StreamStats[] stats = Running();
            stats[1].State = StreamState.Waiting;
            Assert.AreEqual(2, Problems.Find(Labels, stats, new double[3], new double[3], 2, null, false, null, 0, found, out int starting));
            Assert.AreEqual(1, starting);
            Assert.IsEmpty(found);
            Assert.AreEqual("2 streams OK, 1 starting", Problems.Summary(2, 1, false));
            Assert.AreEqual("1 stream OK", Problems.Summary(1, 0, false));
        }

        [Test]
        public void AStreamStillWaitingTenSecondsInHasNotStarted()
        {
            StreamStats[] stats = Running();
            stats[1].State = StreamState.Waiting;
            Assert.AreEqual(2, Find(stats, recordedSeconds: 10));
            Assert.AreEqual(Lamp.Orange, found[0].Lamp);
            Assert.AreEqual("eye_gaze has not started", found[0].Text);
        }

        [Test]
        public void AStreamTheRecorderCallsLateHasNotStarted()
        {
            StreamStats[] stats = Running();
            stats[1].State = StreamState.Late;
            Assert.AreEqual(2, Find(stats, recordedSeconds: 3));
            Assert.AreEqual(Lamp.Orange, found[0].Lamp);
            Assert.AreEqual("eye_gaze has not started", found[0].Text);
        }

        [Test]
        public void AStreamNotRecordedIsAProblem()
        {
            StreamStats[] stats = Running();
            stats[1].State = StreamState.Unavailable;
            Assert.AreEqual(2, Find(stats, recordedSeconds: 3));
            Assert.AreEqual(Lamp.Orange, found[0].Lamp);
            Assert.AreEqual("eye_gaze is not recorded: declare and grant its permission", found[0].Text);
        }

        [Test]
        public void TheWriterIsAProblemOnlyOnceVideoIsDropped()
        {
            Find(Running(), health: new Health { WriterBacklogBytes = 130 * Megabyte, WriterLimitBytes = 256 * Megabyte });
            Assert.IsEmpty(found);
            Find(Running(), health: new Health { WriterBacklogBytes = 256 * Megabyte, WriterLimitBytes = 256 * Megabyte });
            Assert.AreEqual(Lamp.Red, found[0].Lamp);
            Assert.AreEqual("The writer is behind: video is dropped until it catches up", found[0].Text);
            Find(Running(), health: new Health { WriterLimitBytes = 256 * Megabyte, SyncFailed = true });
            StringAssert.StartsWith("A sync to the disk failed", found[0].Text);
        }

        [TestCase(1, null)]
        [TestCase(2, null)]
        [TestCase(3, Lamp.Orange)]
        [TestCase(4, Lamp.Red)]
        public void TheHeadsetIsHotFromSevere(int thermal, Lamp? expected)
        {
            Find(Running(), device: Device(thermal));
            if (expected == null)
            {
                Assert.IsEmpty(found);
                return;
            }
            Assert.AreEqual(expected, found[0].Lamp);
            StringAssert.Contains("(" + Readout.Thermal(thermal) + ")", found[0].Text);
            StringAssert.EndsWith("; the recording goes on", found[0].Text);
        }

        [Test]
        public void StorageIsLowBelow512MegabytesOrAQuarterOfAnHour()
        {
            Find(Running(), device: Device(freeBytes: 400 * Megabyte));
            Assert.AreEqual("400 MB of storage left; the recording stops itself before it runs out", found[0].Text);
            // 10 GB at 20 MB/s lasts under 9 minutes.
            Find(Running(), device: Device(freeBytes: 10L << 30), bytesPerSecond: 20 * Megabyte);
            Assert.AreEqual("The storage is full in 8 min; the recording stops itself before then", found[0].Text);
            Find(Running(), device: Device(freeBytes: 10L << 30), bytesPerSecond: 2 * Megabyte);
            Assert.IsEmpty(found);
            Find(Running(), device: Device(freeBytes: -1), bytesPerSecond: 2 * Megabyte);
            Assert.IsEmpty(found, "free storage unknown");
        }

        static StreamStats Ended(ulong written, ulong dropped = 0, StreamState state = StreamState.Idle) =>
            new StreamStats { State = state, FramesWritten = written, FramesDropped = dropped };

        // Streams that never waited, unless waitingSince says when each began to; endedAt is on the same clock.
        static Problem Verdict(StreamStats[] stats, bool fileFailed, double[] waitingSince = null, double endedAt = 0) =>
            Problems.Verdict(Labels, stats, fileFailed, waitingSince ?? new double[stats.Length], endedAt);

        [Test]
        public void ARecordingWithoutDropsWentWell()
        {
            Problem verdict = Verdict(new[] { Ended(1800), Ended(1800), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Green, verdict.Lamp);
            Assert.AreEqual("3 streams OK, none dropped", verdict.Text);
        }

        [Test]
        public void SamplesDroppedNowAndThenAreCountedButAreNotAProblem()
        {
            Problem verdict = Verdict(new[] { Ended(18000, 12), Ended(1800), Ended(1800, 1) }, false);
            Assert.AreEqual(Lamp.Green, verdict.Lamp);
            Assert.AreEqual("3 streams OK, 13 samples dropped in all", verdict.Text);
        }

        [Test]
        public void TheStreamThatDroppedTheMostIsNamed()
        {
            Problem verdict = Verdict(new[] { Ended(1746, 54), Ended(1764, 36), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Orange, verdict.Lamp);
            Assert.AreEqual("rgb_mr dropped 3% of its samples, and 1 more stream had problems", verdict.Text);
        }

        [Test]
        public void AFailedStreamIsWorseThanDrops()
        {
            Problem verdict = Verdict(new[] { Ended(1746, 54), Ended(0, 0, StreamState.Failed), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Red, verdict.Lamp);
            Assert.AreEqual("eye_gaze failed, and 1 more stream had problems", verdict.Text);
        }

        [Test]
        public void AStreamNotRecordedSpoilsTheVerdict()
        {
            Problem verdict = Verdict(new[] { Ended(1800), Ended(0, 0, StreamState.Unavailable), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Orange, verdict.Lamp);
            Assert.AreEqual("eye_gaze was not recorded", verdict.Text);
        }

        [Test]
        public void EveryStreamFailedIsSaidOnce()
        {
            StreamStats failed = Ended(10, 0, StreamState.Failed);
            Problem verdict = Verdict(new[] { failed, failed, failed }, false);
            Assert.AreEqual(Lamp.Red, verdict.Lamp);
            Assert.AreEqual("All 3 streams failed", verdict.Text);
        }

        [Test]
        public void AFileNotWrittenToItsEndIsOneProblem()
        {
            StreamStats failed = Ended(10, 0, StreamState.Failed);
            Problem verdict = Verdict(new[] { failed, failed, failed }, true);
            Assert.AreEqual(Lamp.Red, verdict.Lamp);
            Assert.AreEqual("The file could not be written to its end", verdict.Text);
        }

        [TestCase(StreamState.Late)]
        [TestCase(StreamState.Waiting)]
        public void AStreamThatNeverStartedIsNamedInTheVerdict(StreamState unstarted)
        {
            Problem verdict = Verdict(new[] { Ended(1800), Ended(0, 0, unstarted), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Orange, verdict.Lamp);
            Assert.AreEqual("eye_gaze never started", verdict.Text);

            Problem withDrop = Verdict(new[] { Ended(1746, 54), Ended(0, 0, unstarted), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Orange, withDrop.Lamp);
            Assert.AreEqual("eye_gaze never started, and 1 more stream had problems", withDrop.Text);

            Problem withFail = Verdict(new[] { Ended(0, 0, StreamState.Failed), Ended(0, 0, unstarted), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Red, withFail.Lamp);
            Assert.AreEqual("rgb_mr failed, and 1 more stream had problems", withFail.Text);
        }

        [Test]
        public void AReopenedStreamWaitingWithWrittenFramesIsNotCalledUnstarted()
        {
            Problem ok = Verdict(new[] { Ended(1800, 0, StreamState.Waiting), Ended(1800), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Green, ok.Lamp);
            Assert.AreEqual("3 streams OK, none dropped", ok.Text);

            Problem dropping = Verdict(new[] { Ended(1746, 54, StreamState.Waiting), Ended(1800), Ended(1800) }, false);
            Assert.AreEqual(Lamp.Orange, dropping.Lamp);
            Assert.AreEqual("rgb_mr dropped 3% of its samples", dropping.Text);
        }

        [Test]
        public void AReopenedStreamThatGaveNothingSinceIsNamedInTheVerdict()
        {
            double[] waitingSince = { 100, 0, 0 };
            StreamStats[] stats = { Ended(1800, 0, StreamState.Waiting), Ended(1800), Ended(1800) };
            Problem silent = Verdict(stats, false, waitingSince, 100 + Problems.StartSeconds);
            Assert.AreEqual(Lamp.Orange, silent.Lamp);
            Assert.AreEqual("rgb_mr gave no samples after it reopened", silent.Text);

            Problem soon = Verdict(stats, false, waitingSince, 100 + Problems.StartSeconds - 1);
            Assert.AreEqual(Lamp.Green, soon.Lamp, "stopped before the camera had time to come back");

            Problem withDrop = Verdict(new[] { Ended(1800, 0, StreamState.Waiting), Ended(1746, 54), Ended(1800) }, false, waitingSince, 200);
            Assert.AreEqual("rgb_mr gave no samples after it reopened, and 1 more stream had problems", withDrop.Text);

            Problem withUnstarted = Verdict(new[] { Ended(1800, 0, StreamState.Waiting), Ended(0, 0, StreamState.Waiting), Ended(1800) }, false,
                waitingSince, 200);
            Assert.AreEqual("eye_gaze never started, and 1 more stream had problems", withUnstarted.Text);

            Problem withFail = Verdict(new[] { Ended(1800, 0, StreamState.Waiting), Ended(0, 0, StreamState.Failed), Ended(1800) }, false,
                waitingSince, 200);
            Assert.AreEqual(Lamp.Red, withFail.Lamp);
            Assert.AreEqual("eye_gaze failed, and 1 more stream had problems", withFail.Text);
        }
    }
}
