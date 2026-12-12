using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Newtonsoft.Json.Linq;
using NUnit.Framework;

namespace Ml2Rec.Tests
{
    public sealed class SessionFolderTests
    {
        static readonly DateTime Time = new DateTime(2026, 1, 2, 3, 4, 5, DateTimeKind.Utc);
        string root;

        [SetUp]
        public void SetUp()
        {
            root = Path.Combine(Path.GetTempPath(), "ml2rec_" + Guid.NewGuid());
            Directory.CreateDirectory(root);
        }

        [TearDown]
        public void TearDown() => Directory.Delete(root, true);

        static JObject Read(SessionFolder folder) => JObject.Parse(File.ReadAllText(Path.Combine(folder.Path, "session.json")));

        [TestCase("app", "p01", "20260102T030405Z_app_p01")]
        [TestCase("com.x.app", "../p 01", "20260102T030405Z_com_x_app____p_01")]
        [TestCase("app", "", "20260102T030405Z_app")]
        [TestCase("app", null, "20260102T030405Z_app")]
        public void IsNamedAfterTheTimeTheAppAndTheLabel(string app, string label, string expected)
        {
            Assert.AreEqual(expected, SessionFolder.Name(Time, app, label));
        }

        [Test]
        public void NeverReusesAFolder()
        {
            SessionFolder a = SessionFolder.Create(root, Time, "app", "x", new JObject());
            SessionFolder b = SessionFolder.Create(root, Time, "app", "x", new JObject());
            Assert.AreEqual(a.Path + "_2", b.Path);
        }

        [Test]
        public void ConcurrentCreatesInTheSameSecondMakeDistinctFolders()
        {
            var tasks = new Task<SessionFolder>[8];
            for (int i = 0; i < tasks.Length; ++i)
                tasks[i] = Task.Run(() => SessionFolder.Create(root, Time, "app", "x", new JObject()));
            Task.WaitAll(tasks);
            var paths = new HashSet<string>();
            foreach (Task<SessionFolder> t in tasks)
            {
                Assert.IsTrue(paths.Add(t.Result.Path), "duplicate folder " + t.Result.Path);
                Assert.IsTrue(File.Exists(Path.Combine(t.Result.Path, "session.json")));
            }
        }

        [Test]
        public void TellsWhatItIsWhileRecordingAndAfter()
        {
            SessionFolder folder = SessionFolder.Create(root, Time, "app", "x", new JObject { ["preset"] = "cv_mr" });
            JObject info = Read(folder);
            Assert.AreEqual("recording", (string)info["status"]);
            Assert.AreEqual("cv_mr", (string)info["preset"]);
            Assert.AreEqual("recording.vrs", (string)info["recordings"][0]["file"]);
            Assert.IsNull(info["recordings"][0]["stopped_utc"]);
            foreach (string part in new[] { "recording.vrs", "recording.vrs_1" }) File.WriteAllText(Path.Combine(folder.Path, part), "");
            folder.Write("complete", new JArray(new JObject { ["label"] = "rgb_cv" }));
            info = Read(folder);
            Assert.AreEqual("complete", (string)info["status"]);
            JToken recording = info["recordings"][0];
            Assert.AreEqual("complete", (string)recording["status"]);
            Assert.AreEqual("rgb_cv", (string)recording["streams"][0]["label"]);
            CollectionAssert.AreEqual(new[] { "recording.vrs", "recording.vrs_1" }, recording["parts"].ToObject<string[]>());
            CollectionAssert.AreEqual(new[] { "recording.vrs", "recording.vrs_1" }, info["files"].ToObject<string[]>());
            Assert.IsNotNull(recording["stopped_utc"]);
            Assert.AreEqual(3, Directory.GetFiles(folder.Path).Length, "no temporary file is left");
        }

        [Test]
        public void ListsTheFilesThatGoOnAfterASleep()
        {
            SessionFolder folder = SessionFolder.Create(root, Time, "app", "x", new JObject());
            File.WriteAllText(Path.Combine(folder.Path, "recording.vrs"), "");
            folder.Write("ended_by_sleep", null, 61.25);
            Assert.AreEqual("recording_2.vrs", SessionFolder.FileName(2));
            folder.Begin("recording_2.vrs", "recording.vrs");
            File.WriteAllText(Path.Combine(folder.Path, "recording_2.vrs"), "");
            Assert.AreEqual("recording", (string)Read(folder)["status"]);
            folder.Write("complete");
            JObject info = Read(folder);
            Assert.AreEqual("complete", (string)info["status"]);
            var recordings = (JArray)info["recordings"];
            Assert.AreEqual(2, recordings.Count);
            Assert.AreEqual("ended_by_sleep", (string)recordings[0]["status"]);
            Assert.AreEqual(61.25, (double)recordings[0]["asleep_s"]);
            Assert.IsNull(recordings[0]["continues"]);
            Assert.AreEqual("recording_2.vrs", (string)recordings[1]["file"]);
            Assert.AreEqual("recording.vrs", (string)recordings[1]["continues"]);
            CollectionAssert.AreEqual(new[] { "recording_2.vrs" }, recordings[1]["parts"].ToObject<string[]>());
            CollectionAssert.AreEqual(new[] { "recording.vrs", "recording_2.vrs" }, info["files"].ToObject<string[]>());
        }

        [Test]
        public void DeletesEverything()
        {
            SessionFolder folder = SessionFolder.Create(root, Time, "app", "x", new JObject());
            File.WriteAllText(Path.Combine(folder.Path, "recording.vrs"), "");
            folder.Delete();
            Assert.IsFalse(Directory.Exists(folder.Path));
        }
    }
}
