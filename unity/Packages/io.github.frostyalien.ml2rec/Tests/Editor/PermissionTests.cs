using System;
using System.Collections.Generic;
using System.IO;
using Ml2Rec.Editor;
using NUnit.Framework;

namespace Ml2Rec.Tests
{
    public class PermissionTests
    {
        readonly Func<string, bool> isGranted = Permissions.IsGranted;
        readonly Action<string[], Action<string, bool>> ask = Permissions.Ask;

        [TearDown]
        public void TearDown()
        {
            Permissions.IsGranted = isGranted;
            Permissions.Ask = ask;
        }

        [Test]
        public void RequestAsksOnlyForTheOnesNotGrantedAndFinishesOnce()
        {
            Permissions.IsGranted = p => p == Permissions.PupilSize || p == Permissions.HandTracking;
            string[] asked = null;
            Action<string, bool> answer = null;
            Permissions.Ask = (ps, a) => { asked = ps; answer = a; };
            int calls = 0;
            HashSet<string> granted = null;
            Permissions.Request(new[]
            {
                Permissions.Camera, Permissions.EyeTracking, Permissions.PupilSize, Permissions.HandTracking, Permissions.Camera,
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
            Permissions.Ask = (ps, a) => Assert.Fail("asked");
            int calls = 0;
            Permissions.Request(new[] { Permissions.Camera, Permissions.HandTracking }, g =>
            {
                ++calls;
                CollectionAssert.AreEquivalent(new[] { Permissions.Camera, Permissions.HandTracking }, g);
            });
            Permissions.Request(new string[0], g => ++calls);
            Assert.AreEqual(2, calls);
        }

        // Project Validation names what the config assets need and the manifest lacks, and changes nothing.
        [Test]
        public void ValidationNamesTheMissingPermissionsAndChangesNothing()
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
            }
            finally
            {
                File.Delete(manifest);
            }
        }
    }
}
