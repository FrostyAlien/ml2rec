using System.Linq;
using Newtonsoft.Json.Linq;
using NUnit.Framework;
using Inspector = Ml2Rec.Editor.RecordingConfigAssetEditor;

namespace Ml2Rec.Tests
{
    // What the RecordingConfig asset's Inspector shows and writes.
    public sealed class InspectorTests
    {
        static JObject Json(string json) => JObject.Parse(json);

        static bool Records(JObject json, string stream) => RecordingConfig.FromJson(json.ToString()).Resolve().Streams.Contains(stream);

        [Test]
        public void SwitchesAPresetsStreamOffAndOnAgain()
        {
            JObject json = Json("{'version': 1, 'preset': 'cv_mr'}");
            Assert.IsTrue(Inspector.IsEnabled(json, Streams.RgbMr));
            Inspector.SetEnabled(json, Streams.RgbMr, false);
            Assert.IsFalse(Inspector.IsEnabled(json, Streams.RgbMr));
            Assert.IsFalse(Records(json, Streams.RgbMr));
            Inspector.SetEnabled(json, Streams.RgbMr, true);
            Assert.IsTrue(JToken.DeepEquals(Json("{'version': 1, 'preset': 'cv_mr', 'streams': {}}"), json), json.ToString());
        }

        [Test]
        public void SwitchesAStreamOffAfterItsOptionsChanged()
        {
            JObject json = Json("{'version': 1, 'streams': {}}");
            Inspector.SetEnabled(json, Streams.RgbCv, true);
            Inspector.SetOption(json, Streams.RgbCv, "width", 1280);
            Inspector.SetEnabled(json, Streams.RgbCv, false);
            Assert.IsFalse(Inspector.IsEnabled(json, Streams.RgbCv));
            Assert.IsFalse(Records(json, Streams.RgbCv));

            json = Json("{'version': 1, 'preset': 'cv_mr'}");
            Inspector.SetOption(json, Streams.RgbMr, "width", 1280);
            Inspector.SetEnabled(json, Streams.RgbMr, false);
            Assert.IsFalse(Inspector.IsEnabled(json, Streams.RgbMr));
            Assert.IsFalse(Records(json, Streams.RgbMr));
        }

        [Test]
        public void ShowsThePresetsSessionOptions()
        {
            Assert.AreEqual("app", (string)Inspector.SessionValue(Json("{'version': 1, 'preset': 'cv_only'}"), "main_camera_owner"));
            JObject json = Json("{'version': 1, 'preset': 'cv_only', 'main_camera_owner': 'library'}");
            Assert.AreEqual("library", (string)Inspector.SessionValue(json, "main_camera_owner"));
        }

        [TestCase("{'version': 1, 'preset': []}", "preset: must be a string")]
        [TestCase("{'version': 1, 'main_camera_owner': 3}", "main_camera_owner: must be a string")]
        [TestCase("{'version': 1, 'streams': []}", "streams: must be an object")]
        [TestCase("{'version': 1, 'streams': {'rgb_cv': 1}}", "streams.rgb_cv: must be an object")]
        [TestCase("{'version': 1, 'streams': {'rgb_cv': {'enabled': 'yes'}}}", "streams.rgb_cv.enabled: must be true or false")]
        [TestCase("{'version': 1, 'streams': {'head_pose': {'rate_hz': 'fast'}}}", "streams.head_pose.rate_hz: must be a number")]
        [TestCase("{'version': 1, 'streams': {'rgb_cv': {'width': 99999999999999999999}}}", "streams.rgb_cv.width: must be an integer")]
        [TestCase("{'version': 1, 'streams': {'rgb_mr': {'capture_mode': null}}}", "streams.rgb_mr.capture_mode: must be a string")]
        [TestCase("{'version': 1, 'outputs': [['gaze_ray_in_world']]}", "outputs: must be a list of strings")]
        public void FallsBackToTheJsonForAValueOfTheWrongType(string json, string problem)
        {
            Assert.AreEqual(problem, Inspector.Unreadable(Json(json)));
        }

        [TestCase("true", null)]
        [TestCase("false", null)]
        [TestCase("1", "must be true or false")]
        [TestCase("'yes'", "must be true or false")]
        public void ShowsAnOnOffOptionAsACheckbox(string value, string problem)
        {
            JObject option = Json("{'type': 'boolean', 'default': false}");
            Assert.AreEqual(problem, Inspector.WrongType(JToken.Parse(value), option));
        }

        [Test]
        public void ShowsEveryValueOfTheRightType()
        {
            JObject json = Json(@"{'version': 1, 'preset': 'nope', 'main_camera_owner': 'me', 'outputs': ['smell'], 'streams': {
                'head_pose': {'rate_hz': 59.5}, 'rgb_cv': {'enabled': false, 'width': 5}, 'lidar': 3}}");
            Assert.IsNull(Inspector.Unreadable(json));
        }

        [Test]
        public void ShowsTheAssetsValueOverThePresetsAndTheRegistrys()
        {
            JObject json = Json("{'version': 1, 'streams': {'head_pose': {'rate_hz': 120}}}");
            Assert.AreEqual(120, (int)Inspector.OptionValue(json, Streams.HeadPose, "rate_hz"));
            Assert.AreEqual(1440, (int)Inspector.OptionValue(json, Streams.RgbCv, "width"));
            Assert.AreEqual("library", (string)Inspector.SessionValue(json, "main_camera_owner"));
            Assert.AreEqual(false, (bool)Inspector.SessionValue(json, "resume_after_sleep"));
        }

        [Test]
        public void RefusesToShowGoingOnAfterASleepThatIsNotOnOrOff()
        {
            Assert.AreEqual("resume_after_sleep: must be true or false", Inspector.Unreadable(Json("{'version': 1, 'resume_after_sleep': 'yes'}")));
            Assert.IsNull(Inspector.Unreadable(Json("{'version': 1, 'resume_after_sleep': true}")));
        }
    }
}
