using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Ml2Rec.Editor;
using Newtonsoft.Json.Linq;
using NUnit.Framework;

namespace Ml2Rec.Tests
{
    public class PermissionTests
    {
        static string Package => UnityEditor.PackageManager.PackageInfo.FindForAssembly(typeof(Recorder).Assembly).resolvedPath;
        static string Cases => Path.Combine(Package, "..", "..", "..", "registry", "availability_cases.json");

        readonly Func<string, bool> isDeclared = Permissions.IsDeclared;
        readonly Func<string, bool> isGranted = Permissions.IsGranted;
        readonly Action<string[], Action<string, bool>> ask = Permissions.Ask;

        [TearDown]
        public void TearDown()
        {
            Permissions.IsDeclared = isDeclared;
            Permissions.IsGranted = isGranted;
            Permissions.Ask = ask;
        }

        static IEnumerable<TestCaseData> SharedCases() =>
            ((JArray)JObject.Parse(File.ReadAllText(Cases))["cases"]).Select(c => new TestCaseData(c).SetName((string)c["name"]));

        // The same cases as Python's: what a start skips, and the outputs left.
        [TestCaseSource(nameof(SharedCases))]
        public void SkipsAsTheSharedCasesSay(JToken c)
        {
            var streams = c["streams"].Values<string>().ToList();
            var declared = new HashSet<string>(c["declared"].Values<string>());
            var granted = new HashSet<string>(c["granted"].Values<string>());
            var skips = Availability.Skips(streams, declared.Contains, granted.Contains);
            JObject got = Availability.Of(streams, skips);
            Assert.IsTrue(JToken.DeepEquals(c["availability"], got), $"{c["name"]}: {got}");
        }

        [Test]
        public void RequestAsksOnlyForTheDeclaredDangerousOnesItLacksAndFinishesOnce()
        {
            Permissions.IsDeclared = p => p != Permissions.FacialExpression;
            Permissions.IsGranted = p => p == Permissions.PupilSize;
            string[] asked = null;
            Action<string, bool> answer = null;
            Permissions.Ask = (ps, a) => { asked = ps; answer = a; };
            int calls = 0;
            HashSet<string> granted = null;
            Permissions.Request(new[]
            {
                Permissions.Camera, Permissions.EyeTracking, Permissions.PupilSize, Permissions.HandTracking,
                Permissions.FacialExpression, Permissions.Camera,
            }, g => { ++calls; granted = g; });
            CollectionAssert.AreEqual(new[] { Permissions.Camera, Permissions.EyeTracking }, asked);
            Assert.AreEqual(0, calls);
            answer(Permissions.Camera, true);
            answer(Permissions.Camera, false);  // a second answer for the same one counts once
            answer(Permissions.SpatialMapping, true);  // never asked
            Assert.AreEqual(0, calls);
            answer(Permissions.EyeTracking, false);
            Assert.AreEqual(1, calls);
            CollectionAssert.AreEquivalent(new[] { Permissions.Camera, Permissions.PupilSize, Permissions.HandTracking }, granted);
            answer(Permissions.EyeTracking, true);
            Assert.AreEqual(1, calls);
        }

        [Test]
        public void RequestWithNothingToAskFinishesAtOnce()
        {
            Permissions.IsDeclared = p => p == Permissions.HandTracking;
            Permissions.Ask = (ps, a) => Assert.Fail("asked");
            int calls = 0;
            Permissions.Request(new[] { Permissions.Camera, Permissions.HandTracking }, g =>
            {
                ++calls;
                CollectionAssert.AreEquivalent(new[] { Permissions.HandTracking }, g);
            });
            Permissions.Request(new string[0], g => ++calls);
            Assert.AreEqual(2, calls);
        }

        [Test]
        public void TheRegistryNamesEachPermissionsLevel()
        {
            Assert.IsTrue(Permissions.IsDangerous(Permissions.Camera));
            Assert.IsFalse(Permissions.IsDangerous(Permissions.HandTracking));
            Assert.IsFalse(Permissions.IsDangerous(Permissions.MarkerTracking));
            Assert.IsTrue(Permissions.IsDangerous(Permissions.SpatialMapping));
        }

        // Project Validation names what the config assets need and the manifest lacks; only the fix changes it.
        [Test]
        public void ValidationNamesTheMissingPermissionsAndChangesNothingUntilTheFix()
        {
            string manifest = Path.Combine(Path.GetTempPath(), "ml2rec_" + Guid.NewGuid() + ".xml");
            File.WriteAllText(manifest,
                "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\">\n" +
                "  <uses-permission android:name=\"com.magicleap.permission.EYE_TRACKING\" />\n  <application />\n</manifest>\n");
            try
            {
                var declared = new HashSet<string>(new[] { Permissions.EyeTracking });
                var configs = new[]
                {
                    ("Assets/A.asset", RecordingConfig.FromPreset("cv_mr")),
                    ("Assets/B.asset", new RecordingConfig().Enable(Streams.EyeGaze)),
                };
                string before = File.ReadAllText(manifest);
                var missing = PermissionValidation.Missing(declared, configs);
                Assert.AreEqual(before, File.ReadAllText(manifest));
                CollectionAssert.AreEquivalent(new[] { Permissions.Camera, Permissions.PupilSize }, missing.Keys);
                CollectionAssert.AreEqual(new[] { "Assets/A.asset" }, missing[Permissions.Camera]);
                CollectionAssert.AreEqual(new[] { "Assets/A.asset", "Assets/B.asset" }, missing[Permissions.PupilSize]);
                StringAssert.Contains("android.permission.CAMERA (for Assets/A.asset)", PermissionValidation.Describe(missing));

                PermissionValidation.AddTo(manifest, missing.Keys);
                PermissionValidation.AddTo(manifest, missing.Keys);
                string after = File.ReadAllText(manifest);
                foreach (string p in new[] { Permissions.Camera, Permissions.PupilSize, Permissions.EyeTracking })
                    Assert.AreEqual(1, after.Split(new[] { p }, StringSplitOptions.None).Length - 1, p);
            }
            finally
            {
                File.Delete(manifest);
            }
        }
    }
}
