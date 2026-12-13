using System.Collections.Generic;
using System.IO;
using System.Linq;
using Newtonsoft.Json.Linq;
using NUnit.Framework;

namespace Ml2Rec.Tests
{
    // The cases that the Python resolver runs too.
    public sealed class ResolverTests
    {
        static string Package => UnityEditor.PackageManager.PackageInfo.FindForAssembly(typeof(Recorder).Assembly).resolvedPath;

        static string RegistryFolder => Path.Combine(Package, "..", "..", "..", "registry");

        static IEnumerable<TestCaseData> Cases()
        {
            JObject cases = JObject.Parse(File.ReadAllText(Path.Combine(RegistryFolder, "resolver_cases.json")));
            foreach (JToken c in cases["cases"]) yield return new TestCaseData(c).SetName((string)c["name"]);
        }

        [TestCaseSource(nameof(Cases))]
        public void ResolvesAsTheSharedCaseSays(JToken c)
        {
            string json = (string)c["json"] ?? c["config"].ToString();
            JObject overrideRegistry = null;
            if (c["max_encoder_sessions"] != null)
            {
                overrideRegistry = (JObject)Registry.Document.DeepClone();
                overrideRegistry["max_encoder_sessions"] = c["max_encoder_sessions"].DeepClone();
            }
            JObject ResolveCase() => overrideRegistry != null
                ? Resolver.Resolve(Registry.Parse(json), overrideRegistry, Registry.Presets)
                : JObject.Parse(RecordingConfig.FromJson(json).Resolve().Json);
            if (c["errors"] != null)
            {
                var e = Assert.Throws<ConfigException>(() => ResolveCase());
                CollectionAssert.AreEqual(c["errors"].Values<string>(), e.Errors);
                return;
            }
            JObject resolved = ResolveCase();
            Assert.AreEqual(c["resolved"].ToString(), resolved.ToString());
        }

        [TestCase("registry.json")]
        [TestCase("presets.json")]
        public void ThePackageHasTheRegistry(string name)
        {
            Assert.AreEqual(File.ReadAllText(Path.Combine(RegistryFolder, name)),
                File.ReadAllText(Path.Combine(Package, "Runtime", "Resources", "ml2rec", name)));
        }

        // A stream is skipped only for a missing permission: a needed stream with one could leave those that need it
        // without their input.
        [Test]
        public void NoNeededStreamNeedsAPermission()
        {
            var streams = (JObject)Registry.Document["streams"];
            foreach (var entry in streams)
                foreach (string needed in entry.Value["needs_streams"]?.Values<string>() ?? new string[0])
                    Assert.IsFalse(streams[needed]["permissions"]?.HasValues ?? false,
                        $"{entry.Key} needs {needed}, which needs a permission: a skip of a needed stream must be designed first");
        }

        [Test]
        public void TheBuilderMakesTheSameDocumentAsJson()
        {
            string built = RecordingConfig.FromPreset("cv_mr").Disable(Streams.RgbMr).Enable(Streams.RenderedPose)
                .Set(Streams.HeadPose, "rate_hz", 500).Want("gaze_ray_in_world").ResumeAfterSleep().ToJson();
            var expected = JObject.Parse(@"{'version': 1, 'preset': 'cv_mr', 'outputs': ['gaze_ray_in_world'], 'resume_after_sleep': true, 'streams': {
                'rgb_mr': {'enabled': false}, 'rendered_pose': {'enabled': true}, 'head_pose': {'rate_hz': 500}}}");
            Assert.IsTrue(JToken.DeepEquals(expected, JObject.Parse(built)), built);
        }

        [Test]
        public void TheStreamsAreTheRegistrysAndNamedInFull()
        {
            var config = new RecordingConfig().Enable(Streams.RgbCv).Enable(Streams.RgbMr).Enable(Streams.EyeGaze)
                .Enable(Streams.GazeBehavior).Enable(Streams.HeadPose).Enable(Streams.RenderedPose).Enable(Streams.Imu);
            string[] all = config.Resolve().Streams.ToArray();
            JObject registry = JObject.Parse(File.ReadAllText(Path.Combine(RegistryFolder, "registry.json")));
            CollectionAssert.AreEqual(((JObject)registry["streams"]).Properties().Select(p => p.Name), all);
        }

        [Test]
        public void TellsWhetherTheRecordingGoesOnAfterASleep()
        {
            Assert.IsFalse(RecordingConfig.FromPreset("cv_mr").Resolve().ResumeAfterSleep);
            Assert.IsTrue(RecordingConfig.FromPreset("cv_mr").ResumeAfterSleep().Resolve().ResumeAfterSleep);
            Assert.IsTrue(RecordingConfig.FromJson("{'version': 1, 'streams': {}, 'resume_after_sleep': true}").Resolve().ResumeAfterSleep);
        }

        [Test]
        public void TellsThePermissions()
        {
            CollectionAssert.AreEqual(new[] { Permissions.Camera, Permissions.EyeTracking, Permissions.PupilSize },
                RecordingConfig.FromPreset("cv_mr").Resolve().Permissions);
            CollectionAssert.IsEmpty(new RecordingConfig().Enable(Streams.Imu).Resolve().Permissions);
        }

        [Test]
        public void EstimatesTheSizeAndTheEncoders()
        {
            ResolvedConfig both = RecordingConfig.FromPreset("cv_mr").Resolve();
            Assert.AreEqual(2, both.EncoderSessions);
            // 10 Mb/s for each video; on the headset the whole recording took 2.5 MB/s.
            Assert.AreEqual(2.5e6 + 4 * 1024 * 30 + 60 * (301 + 51 + 96), both.BytesPerSecond, 2e4);
            ResolvedConfig given = RecordingConfig.FromPreset("cv_only").Set(Streams.RgbCv, "bitrate_bps", 40000000).Resolve();
            Assert.AreEqual(1, given.EncoderSessions);
            Assert.Greater(given.BytesPerSecond, 5e6);
        }

        [Test]
        public void AnAssetHoldsTheDocument()
        {
            var asset = UnityEngine.ScriptableObject.CreateInstance<RecordingConfigAsset>();
            CollectionAssert.Contains(asset.ToConfig().Resolve().Streams, Streams.RgbMr);
            asset.Json = RecordingConfig.FromPreset("gaze_only").ToJson();
            CollectionAssert.DoesNotContain(asset.ToConfig().Resolve().Streams, Streams.RgbCv);
        }

        [Test]
        public void SameOptionsCompareAnyValue()
        {
            var registry = (JObject)Registry.Document.DeepClone();
            registry["streams"]["rgb_cv"]["options"]["capture_mode"] = registry["streams"]["rgb_mr"]["options"]["capture_mode"].DeepClone();
            registry["streams"]["rgb_cv"]["same_options"]["rgb_mr"] = new JArray("fps", "capture_mode");
            JObject Config(string mode) => JObject.Parse(
                "{'version': 1, 'streams': {'rgb_cv': {'fps': 15, 'capture_mode': '" + mode + "'}, 'rgb_mr': {'fps': 15.0, 'capture_mode': 'camera_only'}}}");
            Assert.AreEqual(15.0, (double)Resolver.Resolve(Config("camera_only"), registry, Registry.Presets)["streams"]["rgb_mr"]["fps"]);
            var e = Assert.Throws<ConfigException>(() => Resolver.Resolve(Config("virtual_only"), registry, Registry.Presets));
            CollectionAssert.AreEqual(new[] { "streams.rgb_cv.capture_mode: must equal streams.rgb_mr.capture_mode" }, e.Errors);
        }

        [Test]
        public void AnOnOffOptionTakesTrueOrFalseOnly()
        {
            var registry = (JObject)Registry.Document.DeepClone();
            registry["session"]["keep"] = JObject.Parse("{'type': 'boolean', 'default': false}");
            registry["streams"]["head_pose"]["options"]["flag"] = JObject.Parse("{'type': 'boolean', 'default': true}");
            JObject Config(string keep) => JObject.Parse("{'version': 1, 'streams': {'head_pose': {}}" + keep + "}");
            JObject resolved = Resolver.Resolve(Config(""), registry, Registry.Presets);
            Assert.AreEqual(false, (bool)resolved["keep"]);
            Assert.AreEqual(true, (bool)resolved["streams"]["head_pose"]["flag"]);
            Assert.AreEqual(true, (bool)Resolver.Resolve(Config(", 'keep': true"), registry, Registry.Presets)["keep"]);
            foreach (string wrong in new[] { "1", "'true'", "null" })
            {
                var e = Assert.Throws<ConfigException>(() => Resolver.Resolve(Config(", 'keep': " + wrong), registry, Registry.Presets));
                CollectionAssert.AreEqual(new[] { "keep: must be true or false" }, e.Errors, wrong);
            }
        }

        [Test]
        public void AnOutputWarnsWithoutWhatImprovesIt()
        {
            var registry = (JObject)Registry.Document.DeepClone();
            registry["outputs"]["gaze_ray_in_world"]["improved_by"] = new JArray("imu_left_gyroscope");
            JObject config = JObject.Parse("{'version': 1, 'streams': {'eye_gaze': {}, 'head_pose': {}}, 'outputs': ['gaze_ray_in_world']}");
            JObject resolved = Resolver.Resolve(config, registry, Registry.Presets);
            CollectionAssert.AreEqual(new[] { "outputs.gaze_ray_in_world: better with imu_left_gyroscope" }, resolved["warnings"].Values<string>());
        }
    }
}
