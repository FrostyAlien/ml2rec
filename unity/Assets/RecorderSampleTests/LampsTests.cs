using NUnit.Framework;

namespace Ml2Rec.Samples.Tests
{
    public class LampsTests
    {
        [TestCase(StreamState.Idle, false, Lamp.Off)]
        [TestCase(StreamState.Waiting, false, Lamp.Waiting)]
        [TestCase(StreamState.Running, false, Lamp.Green)]
        [TestCase(StreamState.Running, true, Lamp.Orange)]
        [TestCase(StreamState.Lost, false, Lamp.Orange)]
        [TestCase(StreamState.Late, false, Lamp.Orange)]
        [TestCase(StreamState.Unavailable, false, Lamp.Orange)]
        [TestCase(StreamState.Failed, false, Lamp.Red)]
        [TestCase(StreamState.Failed, true, Lamp.Red)]
        public void AStreamsLampFollowsItsStateAndWhetherItIsDropping(StreamState state, bool dropping, Lamp expected)
        {
            Assert.AreEqual(expected, Lamps.ForStream(state, dropping));
        }

        [Test]
        public void AStreamsTextGivesItsRateCountsAndState()
        {
            var stats = new StreamStats { State = StreamState.Running, RateHz = 29.97f, FramesWritten = 1200 };
            Assert.AreEqual("30 Hz, 1200 written", Lamps.StreamText(stats));
            stats.FramesDropped = 4;
            Assert.AreEqual("30 Hz, 1200 written, 4 dropped", Lamps.StreamText(stats));
            Assert.AreEqual("30 Hz, dropping, 1200 written, 4 dropped", Lamps.StreamText(stats, true));
            stats.State = StreamState.Lost;
            Assert.AreEqual("lost, 1200 written, 4 dropped", Lamps.StreamText(stats));
            stats.State = StreamState.Failed;
            Assert.AreEqual("failed, 1200 written, 4 dropped", Lamps.StreamText(stats));
            stats.State = StreamState.Idle;
            Assert.AreEqual("1200 written, 4 dropped", Lamps.StreamText(stats));
            Assert.AreEqual("waiting for its first sample", Lamps.StreamText(new StreamStats { State = StreamState.Waiting }));
            Assert.AreEqual("late: no sample yet", Lamps.StreamText(new StreamStats { State = StreamState.Late }));
        }

        const ulong Megabyte = 1024 * 1024;

        static Health Writer(ulong backlogMb, ulong limitMb = 256, bool fileFailed = false, bool syncFailed = false) => new Health
        {
            WriterBacklogBytes = backlogMb * Megabyte,
            WriterLimitBytes = limitMb * Megabyte,
            FileFailed = fileFailed,
            SyncFailed = syncFailed,
        };

        [Test]
        public void TheWritersLampTurnsRedWhenVideoIsDroppedOrTheFileFails()
        {
            Assert.AreEqual(Lamp.Off, Lamps.ForWriter(null, false));
            Assert.AreEqual(Lamp.Red, Lamps.ForWriter(null, true), "a failed file stays red after the stop");
            Assert.AreEqual(Lamp.Green, Lamps.ForWriter(Writer(10), false));
            Assert.AreEqual(Lamp.Orange, Lamps.ForWriter(Writer(128), false));
            Assert.AreEqual(Lamp.Red, Lamps.ForWriter(Writer(256), false));
            Assert.AreEqual(Lamp.Orange, Lamps.ForWriter(Writer(0, syncFailed: true), false));
            Assert.AreEqual(Lamp.Red, Lamps.ForWriter(Writer(0, fileFailed: true), false));
            Assert.AreEqual(Lamp.Green, Lamps.ForWriter(Writer(10, limitMb: 0), false), "no limit known");
        }

        [Test]
        public void TheWritersTextSaysHowFarBehindItIs()
        {
            Assert.AreEqual("not writing", Lamps.WriterText(null, false));
            Assert.AreEqual("12.0 MB to write; video is dropped from 256 MB", Lamps.WriterText(Writer(12), false));
            StringAssert.EndsWith("a power cut may lose data", Lamps.WriterText(Writer(12, syncFailed: true), false));
            StringAssert.StartsWith("the file cannot be written", Lamps.WriterText(null, true));
            StringAssert.StartsWith("the file cannot be written", Lamps.WriterText(Writer(0, fileFailed: true), false));
        }
    }
}
