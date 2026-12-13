using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Ml2Rec.Native;
using Newtonsoft.Json.Linq;
using NUnit.Framework;
using UnityEngine;

namespace Ml2Rec.Tests
{
    public sealed unsafe class AppStreamTests
    {
        // The two structs of registry/app_stream_cases.json, which the native writer writes and pytest reads back.
        [StructLayout(LayoutKind.Sequential)]
        struct TrialState
        {
            public long TrialId;
            public Vector3 TargetInWorldM;
            public float ElapsedS;
            public byte Phase;
        }

        [StructLayout(LayoutKind.Sequential)]
        struct Extremes
        {
            public long I64;
            public ulong U64;
            public double F64;
            public int I32;
            public uint U32;
            public float F32;
            public Quaternion HeadQxyzw;
            public fixed float Samples[2];
            public short I16;
            public ushort U16;
            public sbyte I8;
            public byte U8;
        }

        static string Package => UnityEditor.PackageManager.PackageInfo.FindForAssembly(typeof(Recorder).Assembly).resolvedPath;
        static JObject Cases => JObject.Parse(File.ReadAllText(Path.Combine(Package, "..", "..", "..", "registry", "app_stream_cases.json")));

        static RecordingConfig Registered() => new RecordingConfig()
            .RegisterStream<TrialState>("app_trial_state")
            .RegisterStream<Extremes>("app_extremes", 30);

        static Extremes Extreme(bool max)
        {
            var e = new Extremes
            {
                I64 = max ? long.MaxValue : long.MinValue, U64 = max ? ulong.MaxValue : 0,
                F64 = max ? double.MaxValue : -double.MaxValue, I32 = max ? int.MaxValue : int.MinValue, U32 = max ? uint.MaxValue : 0,
                F32 = max ? float.MaxValue : -float.MaxValue, HeadQxyzw = max ? new Quaternion(0.5f, 0.5f, 0.5f, 0.5f) : Quaternion.identity,
                I16 = max ? short.MaxValue : short.MinValue, U16 = max ? ushort.MaxValue : (ushort)0,
                I8 = max ? sbyte.MaxValue : sbyte.MinValue, U8 = max ? byte.MaxValue : (byte)0,
            };
            e.Samples[0] = max ? 2.0f : -0.25f;
            e.Samples[1] = max ? 4.0f : 0.125f;
            return e;
        }

        static string Hex(byte[] bytes) => string.Concat(bytes.Select(b => b.ToString("x2")));

        // A recorder configured with both, on a fake core whose streams are these.
        static (Recorder, FakeSession) Configured()
        {
            var fake = new FakeSession { Labels = new[] { "stats", "app_trial_state", "app_extremes" } };
            var recorder = new Recorder(fake);
            recorder.Configure(Registered().Resolve());
            return (recorder, fake);
        }

        [Test]
        public void TheBuilderDeclaresWhatTheSharedCasesHold()
        {
            JObject resolved = JObject.Parse(Registered().Resolve().Json);
            Assert.IsTrue(JToken.DeepEquals(Cases["app_streams"], resolved["app_streams"]), resolved["app_streams"].ToString());
        }

        [Test]
        public void AWritePassesTheBytesTheSharedCasesHold()
        {
            var (recorder, fake) = Configured();
            try
            {
                AppStream<TrialState> trials = recorder.AppStream<TrialState>("app_trial_state");
                AppStream<Extremes> extremes = recorder.AppStream<Extremes>("app_extremes");
                Assert.AreEqual(Status.Ok, trials.Write(new TrialState { TrialId = 7, TargetInWorldM = new Vector3(1.5f, -2.0f, 3.25f), ElapsedS = 0.5f, Phase = 2 }));
                Assert.AreEqual(Status.Ok, trials.Write(new TrialState { TrialId = long.MinValue, ElapsedS = -1.0f, Phase = 255 }, 1234));
                Assert.AreEqual(Status.Ok, extremes.Write(Extreme(false)));
                Assert.AreEqual(Status.Ok, extremes.Write(Extreme(true)));
                JObject records = (JObject)Cases["records"];
                string[] expected = records["app_trial_state"].Concat(records["app_extremes"]).Select(r => (string)r["bytes"]).ToArray();
                CollectionAssert.AreEqual(expected, fake.AppWrites.Select(w => Hex(w.Bytes)).ToArray());
                CollectionAssert.AreEqual(new[] { 1, 1, 2, 2 }, fake.AppWrites.Select(w => w.Stream).ToArray());  // by label
                CollectionAssert.AreEqual(new[] { 0L, 1234L, 0L, 0L }, fake.AppWrites.Select(w => w.TNs).ToArray());
            }
            finally
            {
                recorder.Dispose();
            }
        }

        [Test]
        public void AWriteReturnsWhatTheCoreSaysAndNeverCallsItWhenItCannot()
        {
            var (recorder, fake) = Configured();
            AppStream<TrialState> trials = recorder.AppStream<TrialState>("app_trial_state");
            fake.AppWriteStatus = (int)Status.Full;
            Assert.AreEqual(Status.Full, trials.Write(default));
            Assert.AreEqual(Status.InvalidArg, trials.Write(default, 0));  // 0 is not a time: Write(value) stamps now
            Assert.AreEqual(1, fake.AppWrites.Count);
            recorder.Dispose();
            Assert.AreEqual(Status.State, trials.Write(default));
            Assert.AreEqual(1, fake.AppWrites.Count);
        }

        [Test]
        public void AStopAskedForEndsAdmissionAtOnce()
        {
            var (recorder, fake) = Configured();
            recorder.SetConsent(Consent.NotRequired, "test");
            AppStream<TrialState> trials = recorder.AppStream<TrialState>("app_trial_state");
            Assert.AreEqual(Status.Ok, recorder.Start(Path.Combine(Path.GetTempPath(), "ml2rec-app-stop.vrs")));
            Assert.AreEqual(Status.Ok, trials.Write(default));
            fake.StopGate = new ManualResetEventSlim(false);  // the core's stop waits
            Task stop = recorder.StopAsync();
            Assert.AreEqual(Status.State, trials.Write(default));  // before the core has stopped
            Assert.AreEqual(1, fake.AppWrites.Count);
            fake.StopGate.Set();
            stop.Wait();
            recorder.Dispose();
        }

        [Test]
        public void AHandleIsForTheTypeRegisteredUnderItsName()
        {
            var unconfigured = new Recorder(new FakeSession());
            Assert.Throws<InvalidOperationException>(() => unconfigured.AppStream<TrialState>("app_trial_state"));
            unconfigured.Dispose();
            var (recorder, _) = Configured();
            StringAssert.Contains("registered as TrialState, not Extremes",
                Assert.Throws<ArgumentException>(() => recorder.AppStream<Extremes>("app_trial_state")).Message);
            Assert.Throws<ArgumentException>(() => recorder.AppStream<TrialState>("app_other"));
            recorder.Dispose();
        }

        [StructLayout(LayoutKind.Sequential)] struct WithBool { public float X; public bool On; }
        [StructLayout(LayoutKind.Sequential)] struct WrongOrder { public byte Phase; public long Id; }
        [StructLayout(LayoutKind.Sequential)] struct WrongOrderNoPadding { public int A; public int B; public long Id; }
        [StructLayout(LayoutKind.Sequential, Pack = 1)] struct Packed { public long Id; public byte Phase; }
        [StructLayout(LayoutKind.Sequential)] struct BadQuaternion { public Quaternion Head; }
        [StructLayout(LayoutKind.Sequential)] struct IntBuffer { public fixed int Counts[2]; }
        [StructLayout(LayoutKind.Sequential)] struct WithVector2 { public Vector2 Point; }
        [StructLayout(LayoutKind.Explicit)] struct ExplicitLayout { [FieldOffset(0)] public float X; }
        [StructLayout(LayoutKind.Sequential)] struct Empty { }

        [Test]
        public void TheBuilderRefusesWhatItCannotMap()
        {
            void Refused<T>(string what) where T : unmanaged =>
                StringAssert.Contains(what, Assert.Throws<ArgumentException>(() => new RecordingConfig().RegisterStream<T>("app_x")).Message);
            Refused<WithBool>("WithBool.On: bool has no one size");
            Refused<WrongOrder>("WrongOrder.Id: i64 after a smaller field: the fields go in order of falling alignment");
            Refused<WrongOrderNoPadding>("WrongOrderNoPadding.Id: i64 after a smaller field");
            Refused<Packed>("Pack = 1 is refused");
            Refused<BadQuaternion>("a Quaternion's name ends in Qxyzw");
            Refused<IntBuffer>("a fixed buffer is of float");
            Refused<WithVector2>("Vector2 cannot be recorded");
            Refused<ExplicitLayout>("LayoutKind.Sequential");
            Refused<Empty>("has no field");
            var config = new RecordingConfig().RegisterStream<TrialState>("app_x");
            StringAssert.Contains("registered twice", Assert.Throws<ArgumentException>(() => config.RegisterStream<Extremes>("app_x")).Message);
        }

        [Test]
        public void AJsonConfigWithItsOwnAppStreamsIsRefusedWithAdvice()
        {
            var e = Assert.Throws<ConfigException>(() => RecordingConfig.FromJson(
                "{\"version\": 1, \"streams\": {}, \"app_streams\": {\"app_x\": {\"fields\": [{\"name\": \"x\", \"type\": \"f32\"}]}}}").Resolve());
            StringAssert.Contains("app_streams: declare app streams in code, with RecordingConfig.RegisterStream<T>", e.Message);
        }

        [Test]
        public void NamesBecomeSnakeCaseByOneRule()
        {
            Assert.AreEqual("target_in_world_m", AppStreamLayout.SnakeCase("TargetInWorldM"));
            Assert.AreEqual("i64", AppStreamLayout.SnakeCase("I64"));
            Assert.AreEqual("head_qxyzw", AppStreamLayout.SnakeCase("HeadQxyzw"));
            Assert.AreEqual("pos2_d", AppStreamLayout.SnakeCase("Pos2D"));
            Assert.AreEqual("T_world_head_txyz_m", AppStreamLayout.SnakeCase("T_WorldHead_TxyzM"));
            Assert.AreEqual("phase", AppStreamLayout.SnakeCase("phase"));
        }

        [Test]
        public void TheEstimateCountsEachRecordsTimeAndFields()
        {
            double without = new RecordingConfig().Resolve().BytesPerSecond;
            double with = new RecordingConfig().RegisterStream<TrialState>("app_t", 50).RegisterStream<Extremes>("app_e").Resolve().BytesPerSecond;
            Assert.AreEqual(50 * (25 + 8), with - without, 1e-9);  // an event stream counts 0
        }

        // The native layout as the C# mirrors have it, which the core's must match.
        static uint Size(uint id) => id switch
        {
            4 => (uint)sizeof(FrameInput), 5 => (uint)sizeof(StreamStats), 6 => (uint)sizeof(XrHandles), 7 => (uint)sizeof(Health),
            8 => (uint)sizeof(NativeGazeSample), 9 => (uint)sizeof(NativeLiveFrame), 10 => (uint)sizeof(LiveFrameStats), 11 => (uint)sizeof(DeviceStatus),
            _ => 0,
        };

        static Type Mirror(uint id) => new[] { null, null, null, null, typeof(FrameInput), typeof(StreamStats), typeof(XrHandles), typeof(Health),
            typeof(NativeGazeSample), typeof(NativeLiveFrame), typeof(LiveFrameStats), typeof(DeviceStatus) }[id];

        static uint Offset(uint id, uint field)
        {
            var fields = Mirror(id).GetFields(System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.Public | System.Reflection.BindingFlags.NonPublic);
            return field < fields.Length ? (uint)Marshal.OffsetOf(Mirror(id), fields[field].Name) : uint.MaxValue;
        }

        [Test]
        public void TheAbiCheckComparesTheVersionAndEveryFieldsOffset()
        {
            Assert.IsNull(NativeMethods.CheckAbi(() => 16, Size, Offset));
            StringAssert.Contains("ABI version 15, expected 16", NativeMethods.CheckAbi(() => 15, Size, Offset));
            StringAssert.Contains("StreamStats.Reason: C# at byte 72, native at 76",
                NativeMethods.CheckAbi(() => 16, Size, (id, f) => id == 5 && f == 10 ? 76u : Offset(id, f)));
            StringAssert.Contains("Health: the native struct has more fields",
                NativeMethods.CheckAbi(() => 16, Size, (id, f) => id == 7 && f == 6 ? 40u : Offset(id, f)));
        }

        [Test]
        public void AMismatchedLibraryGetsNoOtherCall()
        {
            bool made = false;
            var e = Assert.Throws<InvalidOperationException>(() => new Recorder(true, () => "ABI version 15, expected 16", () =>
            {
                made = true;
                return new FakeSession();
            }));
            StringAssert.Contains("ABI mismatch: ABI version 15", e.Message);
            Assert.IsFalse(made);
        }
    }
}
