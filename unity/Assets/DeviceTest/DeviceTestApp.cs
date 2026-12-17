// Device test app: runs one test per launch, chosen by intent extras, writes its
// results under persistentDataPath/runs/<run>/ and quits. Driven by tools/device/run.sh over adb.
//
//   mode=heap                    managed allocation per frame with each part turned on in turn
//   mode=record                  gaze, head and RGB video
//     preset                     a preset (default cv_mr), which these change:
//     rgb=none                   no video
//     streams=cv,mr              which RGB streams
//     main_owner=library|app     override the preset's Main camera ownership
//     width, height, fps, bitrate
//     duration (s), target (0/1)
//     rendered=1                 the rendered pose stream
//     imu=0                      no headset IMU (default on)
//     headrate                   head poses per second (default 60)
//     text=0                     no text while recording, unless something fails
//     repeat=N                   N recordings in a row, in recording_00.vrs and so on
//     session=1                  a session folder, in place of one file
//     discard=1                  discard the recording at its end
//     cues=1                     eye test: hold still, turn, nod, a third of the duration each
//     live=N                     live frames: every Nth CV frame, taken and returned on every Unity frame
//     live_width, live_height    live CV size in pixels, 0 for automatic
//     raw=N                      with live: every Nth live frame also saved raw, for frame_accuracy_check.py
//     hold_live=S                with live: hold 4 distinct live leases for S seconds mid-run (backpressure)
using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Ml2Rec.Native;
using Newtonsoft.Json.Linq;
using UnityEngine;
using UnityEngine.XR;

namespace Ml2Rec.DeviceTest
{
    public sealed class DeviceTestApp : MonoBehaviour
    {
        Dictionary<string, string> args;
        string runDir;
        TextMesh status;
        Transform target;
        Camera cam;
        Recorder recorder;
        readonly StringBuilder log = new StringBuilder();
        double startedAt;
        bool headTracking = true;
        bool liveSubscriber;
        LiveTiming liveTiming;
        bool loggedFirstLiveFrame;
        byte lastLuma;
        float holdLiveS;
        bool holdLiveDone;
        double holdReleaseAt;
        readonly List<LiveFrame> heldLiveFrames = new List<LiveFrame>(4);
        Thread rawSaver;
        volatile bool rawSaving;

        void Awake()
        {
            Application.targetFrameRate = 60;
            QualitySettings.vSyncCount = 0;
            cam = Camera.main;
            BuildScene();
        }

        IEnumerator Start()
        {
            args = ReadIntentExtras();
            string mode = Arg("mode", "record");
            string run = DateTime.UtcNow.ToString("yyyyMMdd'T'HHmmss'Z'", CultureInfo.InvariantCulture) + "_" + mode;
            runDir = Path.Combine(Application.persistentDataPath, "runs", run);
            Directory.CreateDirectory(runDir);
            Log($"run {run} args {string.Join(" ", args)}");
            if (!NativeMethods.Available)
            {
                Show("ml2rec needs a Magic Leap 2 player build");
                yield break;
            }
            string abi = NativeMethods.CheckAbi();
            if (abi != null)
            {
                Finish("FAIL", "ABI mismatch: " + abi);
                yield break;
            }
            HashSet<string> granted = null;
            Permissions.Request(new[] { Permissions.Camera, Permissions.EyeTracking, Permissions.PupilSize }, g => granted = g);
            while (granted == null) yield return null;
            Log("granted: " + string.Join(",", granted));
            // Let the eye tracker start after the permission is granted.
            yield return new WaitForSeconds(1f);

            switch (mode)
            {
                case "heap":
                    yield return RunHeap();
                    break;
                case "record":
                    yield return RunRecording(mode);
                    break;
                default:
                    Finish("FAIL", "unknown mode " + mode);
                    break;
            }
        }

        // Managed bytes allocated per frame, with one part switched on at a time.
        IEnumerator RunHeap()
        {
            float seconds = ArgF("phase", 8);
            var report = new StringBuilder();
            headTracking = false;
            Show("");
            yield return new WaitForSeconds(2f);
            yield return Measure("nothing", seconds, report);
            headTracking = true;
            yield return Measure("head tracking camera", seconds, report);
            recorder = new Recorder();
            recorder.SetConsent(Consent.NotRequired, "device_test");
            recorder.Configure(RecordingConfig.FromPreset("gaze_only"));
            Log("start: " + recorder.Start(Path.Combine(runDir, "recording.vrs")));
            yield return Measure("+ recorder, no WriteFrame", seconds, report);
            var driver = gameObject.AddComponent<RecorderDriver>();
            driver.Recorder = recorder;
            yield return Measure("+ WriteFrame", seconds, report);
            yield return Measure("+ status text", seconds, report, true);
            driver.enabled = false;
            // Other code allocates too, so the recorder's own calls are measured without any frame between
            // them. The control allocates on purpose, to show that the measure sees it.
            report.Append(CallBytes("WriteFrame", 2000, () => recorder.WriteFrame()));
            report.Append(CallBytes("GetStats", 2000, () => recorder.GetStats(0)));
            report.Append(CallBytes("TryGetLatestGaze", 2000, () => recorder.TryGetLatestGaze(out _)));
            report.Append(CallBytes("TryGetGazeAt", 2000, () => recorder.TryGetGazeAt(Clock.NowNs - 100000000, out _)));
            report.Append(CallBytes("Mark", 2000, () => recorder.Mark("heap", "{\"n\": 1}")));
            report.Append(CallBytes("a span", 2000, () => recorder.EndSpan(recorder.BeginSpan("heap"))));
            report.Append(CallBytes("control: new byte[100]", 2000, () => { allocated = new byte[100]; }));
            string problems = StopRecording();
            Log("heap bytes per frame\n" + report);
            Finish(problems.Length > 0 ? "FAIL" : "DONE", "heap measured");
        }

        byte[] allocated;

        static string CallBytes(string what, int calls, Action action)
        {
            action();
            GC.Collect();
            long before = GC.GetTotalMemory(false);
            int collections = GC.CollectionCount(0);
            for (int i = 0; i < calls; ++i) action();
            long grown = GC.GetTotalMemory(false) - before;
            return $"{what}: {(double)grown / calls:F1} B/call over {calls} calls in a row, {GC.CollectionCount(0) - collections} collections\n";
        }

        IEnumerator Measure(string what, float seconds, StringBuilder report, bool text = false)
        {
            long previous = GC.GetTotalMemory(false), grown = 0;
            int frames = 0, collections = GC.CollectionCount(0), shown = 0;
            double end = Time.realtimeSinceStartupAsDouble + seconds;
            while (Time.realtimeSinceStartupAsDouble < end)
            {
                long now = GC.GetTotalMemory(false);
                if (now > previous) grown += now - previous;
                previous = now;
                ++frames;
                if (text && (int)(Time.realtimeSinceStartupAsDouble * 2) != shown)
                {
                    shown = (int)(Time.realtimeSinceStartupAsDouble * 2);
                    Show("status " + shown);
                }
                yield return null;
            }
            report.Append($"{what}: {(double)grown / frames:F0} B/frame over {frames} frames, {GC.CollectionCount(0) - collections} collections\n");
        }

        string recordProblems;

        IEnumerator RunRecording(string mode)
        {
            int repeat = ArgI("repeat", 1);
            var problems = new List<string>();
            for (int i = 0; i < repeat; ++i)
            {
                string file = repeat == 1 ? "recording.vrs" : $"recording_{i:D2}.vrs";
                if (repeat > 1) Log(file);
                yield return Record(mode, file);
                if (recordProblems.Length > 0) problems.Add(repeat > 1 ? file + ": " + recordProblems : recordProblems);
            }
            if (problems.Count > 0) Finish("FAIL", string.Join("; ", problems));
            else Finish("DONE", "recording finished");
        }

        // Leaves what went wrong in recordProblems.
        IEnumerator Record(string mode, string file)
        {
            recordProblems = "";
            float duration = ArgF("duration", 600);
            recorder = new Recorder();
            recorder.SetConsent(Consent.NotRequired, "device_test");
            recorder.SetTag("app", "ml2rec_device_test");
            recorder.SetTag("test_mode", mode);
            recorder.SetTag("test_args", string.Join(" ", args));
            try
            {
                ResolvedConfig config = recorder.Configure(Config());
                foreach (string warning in config.Warnings) Log("warning: " + warning);
            }
            catch (Exception e)
            {
                recordProblems = e.Message.Replace("\"", "'");
                recorder.Dispose();
                recorder = null;
                yield break;
            }
            if (ArgI("target", 1) != 0)
            {
                // At eye level, 1.5 m ahead of where the head faces now.
                Vector3 ahead = Vector3.ProjectOnPlane(cam.transform.forward, Vector3.up).normalized;
                target.position = cam.transform.position + ahead * 1.5f;
                target.gameObject.SetActive(true);
                // The scene has no XR Origin: its world is the tracking space.
                if (WorldSpace.TryFromUnity(target.position, null, out Vector3 p))
                    recorder.SetTag("target_position_in_world_m", string.Format(CultureInfo.InvariantCulture, "{0:F4},{1:F4},{2:F4}", p.x, p.y, p.z));
                else
                    Log("the target's position in world is not known: no tag");
            }
            string vrsPath = Path.Combine(runDir, file);
            double startMs = Time.realtimeSinceStartupAsDouble * 1000;
            Status startStatus = ArgI("session", 0) != 0 ? recorder.StartSession(runDir, "test") : recorder.Start(vrsPath);
            startMs = Time.realtimeSinceStartupAsDouble * 1000 - startMs;
            Log($"start: {startStatus} {NativeMethods.LastError()} took {startMs:F0} ms");
            var driver = gameObject.AddComponent<RecorderDriver>();
            driver.Recorder = recorder;
            driver.StreamChanged += (label, before, now) => Log($"{label}: {before} -> {now}");
            startedAt = Time.realtimeSinceStartupAsDouble;
            liveSubscriber = ArgI("live", 0) > 0;
            liveTiming = liveSubscriber ? new LiveTiming() : null;
            loggedFirstLiveFrame = false;
            holdLiveS = ArgF("hold_live", 0);
            holdLiveDone = holdLiveS <= 0f;
            holdReleaseAt = 0;
            ReleaseHeldLiveFrames();
            if (liveSubscriber && ArgI("raw", 0) > 0) StartRawSaver(ArgI("raw", 0));
            long span = recorder.BeginSpan("test", "{\"file\": \"" + file + "\"}");
            var sb = new StringBuilder(256);
            while (Time.realtimeSinceStartupAsDouble - startedAt < duration)
            {
                sb.Clear();
                double elapsed = Time.realtimeSinceStartupAsDouble - startedAt;
                if (ArgI("cues", 0) != 0)
                {
                    string[] cues = { "LOOK AT THE DOT, HOLD STILL", "LOOK AT THE DOT, TURN YOUR HEAD SLOWLY LEFT AND RIGHT", "LOOK AT THE DOT, NOD SLOWLY" };
                    sb.Append(cues[Math.Min(2, (int)(elapsed / duration * 3))]).Append("\n\n");
                }
                sb.Append(mode).Append("  ").Append((int)(Time.realtimeSinceStartupAsDouble - startedAt)).Append(" / ").Append((int)duration).Append(" s\n");
                bool problem = recorder.FileFailed;
                if (problem) sb.Append("THE FILE CANNOT BE WRITTEN\n");
                for (int i = 0; i < recorder.StreamCount; ++i)
                {
                    StreamStats st = recorder.GetStats(i);
                    bool waiting = st.State == StreamState.Waiting && Time.realtimeSinceStartupAsDouble - startedAt > 2;
                    bool bad = st.State == StreamState.Failed || st.State == StreamState.Lost || waiting;
                    problem |= bad;
                    string label = recorder.GetLabel(i);
                    if (!bad && !IsDataStream(label)) continue;
                    sb.Append(label).Append(": ").Append(st.FramesWritten).Append(" written, ").Append(st.FramesDropped).Append(" dropped");
                    if (bad) sb.Append("  ").Append(st.State.ToString().ToUpperInvariant());
                    sb.Append('\n');
                }
                status.color = problem ? Color.red : Color.white;
                Show(problem || ArgI("text", 1) != 0 ? sb.ToString() : "");
                yield return new WaitForSeconds(0.5f);
            }
            Log($"gaze {recorder.TryGetLatestGaze(out GazeSample gaze)}, {(Clock.NowNs - gaze.TNs) * 1e-6:F1} ms old; 100 ms back {recorder.TryGetGazeAt(Clock.NowNs - 100000000, out _)}; " +
                $"writer {recorder.TryGetHealth(out Health health)}, {health.WriterBacklogBytes} bytes behind; clock to display {(Clock.PredictedDisplayTimeNs - Clock.NowNs) * 1e-6:F1} ms");
            recorder.Mark("stopping", null, Clock.PredictedDisplayTimeNs);
            recorder.EndSpan(span);
            liveSubscriber = false;
            ReleaseHeldLiveFrames();
            StopRawSaver();
            string problems = FinalStats();
            double began = Time.realtimeSinceStartupAsDouble, longestMs = 0;
            Task stop = ArgI("discard", 0) != 0 ? recorder.DiscardAsync() : recorder.StopAsync();
            while (!stop.IsCompleted)
            {
                yield return null;
                longestMs = Math.Max(longestMs, Time.unscaledDeltaTime * 1000);
            }
            Log($"stop took {(Time.realtimeSinceStartupAsDouble - began) * 1000:F0} ms, longest Unity frame {longestMs:F0} ms");
            if (stop.IsFaulted)
            {
                Log("stop failed: " + stop.Exception.GetBaseException().Message);
                problems += " stop";
            }
            Try("dispose", recorder.Dispose);
            recorder = null;
            Destroy(driver);
            if (problems.Length > 0) recordProblems = "streams without data: " + problems;
        }

        RecordingConfig Config()
        {
            RecordingConfig config = RecordingConfig.FromPreset(Arg("preset", "cv_mr")).Set(Streams.HeadPose, "rate_hz", ArgF("headrate", 60));
            if (args.TryGetValue("main_owner", out string owner))
            {
                var requested = JObject.Parse(config.ToJson());
                requested["main_camera_owner"] = owner;
                config = RecordingConfig.FromJson(requested.ToString());
            }
            if (ArgI("rendered", 0) != 0) config.Enable(Streams.RenderedPose);
            if (ArgI("imu", 1) == 0) config.Disable(Streams.Imu);
            if (ArgI("live", 0) > 0) config.Set(Streams.RgbCv, "live_frame_interval_frames", (long)ArgI("live", 0));
            int liveWidth = ArgI("live_width", 0);
            int liveHeight = ArgI("live_height", 0);
            if (liveWidth != 0) config.Set(Streams.RgbCv, "live_width", (long)liveWidth);
            if (liveHeight != 0) config.Set(Streams.RgbCv, "live_height", (long)liveHeight);
            string videos = Arg("rgb", "") == "none" ? "none" : Arg("streams", "");
            foreach ((string name, string stream) in new[] { ("cv", Streams.RgbCv), ("mr", Streams.RgbMr) })
            {
                if (videos.Length > 0 && Array.IndexOf(videos.Split(','), name) < 0)
                {
                    config.Disable(stream);
                    continue;
                }
                foreach ((string arg, string option) in new[] { ("width", "width"), ("height", "height"), ("fps", "fps"), ("bitrate", "bitrate_bps") })
                    if (args.ContainsKey(arg)) config.Set(stream, option, (long)ArgI(arg, 0));
            }
            return config;
        }

        static bool IsDataStream(string label) => !label.StartsWith("time_") && label != "stats" && label != "unity_frame";

        /// <summary>Logs every stream's counts. Returns the streams that failed or recorded nothing.</summary>
        string FinalStats()
        {
            var sb = new StringBuilder();
            var problems = new List<string>();
            for (int i = 0; i < recorder.StreamCount; ++i)
            {
                string label = recorder.GetLabel(i);
                StreamStats st = recorder.GetStats(i);
                sb.Append($"{label}: in {st.FramesIn} written {st.FramesWritten} dropped {st.FramesDropped} gaps {st.Gaps} rate {st.RateHz:F1} bytes {st.BytesWritten} state {st.State}");
                if (st.FramesInputBusy > 0) sb.Append($" input_busy {st.FramesInputBusy}");
                sb.Append('\n');
                if (st.State == StreamState.Failed || st.State == StreamState.Lost || st.FramesWritten == 0) problems.Add(label);
            }
            if (recorder.TryGetLiveFrameStats(out LiveFrameStats live))
                sb.Append($"live frames: in {live.FramesIn} published {live.FramesPublished} skipped {live.FramesSkipped} unmatched {live.FramesUnmatched} taken by the app {liveTiming?.Taken ?? 0}\n");
            liveTiming?.Append(sb);
            Log("final stats\n" + sb);
            return string.Join(", ", problems);
        }

        /// <summary>Stops the session at once, for shutdown. Returns the streams that failed or recorded nothing.</summary>
        string StopRecording()
        {
            if (recorder == null) return "";
            liveSubscriber = false;
            ReleaseHeldLiveFrames();
            StopRawSaver();
            string problems = FinalStats();
            Try("dispose", recorder.Dispose);
            recorder = null;
            return problems;
        }

        // A frame's raw copy is named by its sensor timestamp, which the recorded frame has too. The files are
        // written on their own thread, off Unity's.
        void StartRawSaver(int everyN)
        {
            string dir = Path.Combine(runDir, "raw_rgb_cv");
            Directory.CreateDirectory(dir);
            rawSaving = true;
            rawSaver = new Thread(() =>
            {
                long last = 0, seen = 0, saved = 0;
                while (rawSaving)
                {
                    if (recorder.TryAcquireLatestFrame(out LiveFrame frame))
                    {
                        using (frame)
                        {
                            if (frame.Native.RawCaptureTimeNs != last && seen++ % everyN == 0)
                            {
                                string name = $"{frame.Native.RawCaptureTimeNs}_{frame.Width}x{frame.Height}.nv12";
                                using (var f = new FileStream(Path.Combine(dir, name), FileMode.Create, FileAccess.Write, FileShare.None, 1))
                                {
                                    f.Write(frame.Y.AsReadOnlySpan());
                                    f.Write(frame.UV.AsReadOnlySpan());
                                }
                                ++saved;
                            }
                            last = frame.Native.RawCaptureTimeNs;
                        }
                    }
                    Thread.Sleep(5);
                }
                Debug.Log($"[ml2rec] raw copies: {saved} of {seen} live frames");
            }) { Name = "raw copies" };
            rawSaver.Start();
        }

        void StopRawSaver()
        {
            rawSaving = false;
            rawSaver?.Join();
            rawSaver = null;
        }

        void ReleaseHeldLiveFrames()
        {
            for (int i = 0; i < heldLiveFrames.Count; ++i) heldLiveFrames[i].Dispose();
            heldLiveFrames.Clear();
        }

        bool TryReadLiveFrame(out LiveFrame frame)
        {
            long startNs = Clock.NowNs;
            bool acquired = recorder.TryAcquireLatestFrame(out frame);
            long endNs = Clock.NowNs;
            liveTiming.Observe(startNs, endNs, acquired, frame.Native.RawCaptureTimeNs, frame.TNs);
            return acquired;
        }

        void Update()
        {
            // An app that uses each newest frame and gives it back (or holds 4 leases when hold_live > 0).
            if (liveSubscriber && recorder != null)
            {
                double now = Time.realtimeSinceStartupAsDouble;
                if (!holdLiveDone && heldLiveFrames.Count == 4 && now >= holdReleaseAt)
                {
                    ReleaseHeldLiveFrames();
                    holdLiveDone = true;
                    Log($"hold_live: released 4 leases at {now - startedAt:F1}s");
                }
                if (heldLiveFrames.Count < 4 && TryReadLiveFrame(out LiveFrame frame))
                {
                    lastLuma = frame.Y[0];  // touches the pixels, as a user would
                    if (!loggedFirstLiveFrame)
                    {
                        loggedFirstLiveFrame = true;
                        unsafe
                        {
                            NativeLiveFrame native = frame.Native;
                            float* k = native.Intrinsics;
                            Log($"first live frame: {frame.Width}x{frame.Height} Y={frame.Y.Length} UV={frame.UV.Length} " +
                                $"rawTs={native.RawCaptureTimeNs} tNs={frame.TNs} intrValid={native.IntrinsicsValid} " +
                                $"w={k[0]} h={k[1]} fx={k[2]} fy={k[3]} cx={k[4]} cy={k[5]} poseValid={frame.CameraPoseValid}");
                        }
                    }
                    if (!holdLiveDone && now - startedAt >= 15.0)
                    {
                        bool duplicate = false;
                        for (int i = 0; i < heldLiveFrames.Count; ++i)
                            if (heldLiveFrames[i].Native.RawCaptureTimeNs == frame.Native.RawCaptureTimeNs) duplicate = true;
                        if (!duplicate)
                        {
                            heldLiveFrames.Add(frame);
                            if (heldLiveFrames.Count == 4)
                            {
                                holdReleaseAt = now + holdLiveS;
                                Log($"hold_live: acquired 4 distinct leases at {now - startedAt:F1}s, holding {holdLiveS:F1}s");
                            }
                        }
                        else
                        {
                            frame.Dispose();
                        }
                    }
                    else
                    {
                        frame.Dispose();
                    }
                }
            }
            if (!headTracking) return;
            // Head pose drives the camera, so the fixation target stays fixed in the world.
            InputDevice head = InputDevices.GetDeviceAtXRNode(XRNode.Head);
            if (head.TryGetFeatureValue(CommonUsages.devicePosition, out Vector3 p)) cam.transform.localPosition = p;
            if (head.TryGetFeatureValue(CommonUsages.deviceRotation, out Quaternion q)) cam.transform.localRotation = q;
        }

        void OnApplicationQuit()
        {
            StopRecording();
        }

        void OnApplicationPause(bool paused)
        {
            Log("pause " + paused);
        }

        void BuildScene()
        {
            var text = new GameObject("Status");
            text.transform.SetParent(cam.transform, false);
            text.transform.localPosition = new Vector3(0, -0.12f, 1.0f);
            status = text.AddComponent<TextMesh>();
            status.font = Resources.GetBuiltinResource<Font>("LegacyRuntime.ttf");
            text.GetComponent<MeshRenderer>().sharedMaterial = status.font.material;
            status.characterSize = 0.004f;
            status.fontSize = 48;
            status.anchor = TextAnchor.MiddleCenter;
            status.color = Color.white;

            target = GameObject.CreatePrimitive(PrimitiveType.Sphere).transform;
            target.name = "FixationTarget";
            Destroy(target.GetComponent<Collider>());
            // The default material's shader is not in the build and draws pink; the text shader is.
            target.GetComponent<MeshRenderer>().sharedMaterial = new Material(status.font.material.shader)
            {
                mainTexture = Texture2D.whiteTexture,
                color = Color.white,
            };
            target.localScale = Vector3.one * 0.02f;
            target.gameObject.SetActive(false);
        }

        void Show(string message) => status.text = message;

        void Log(string message)
        {
            string line = $"{Time.realtimeSinceStartupAsDouble:F3} {message}";
            Debug.Log("[ml2rec] " + line);
            log.AppendLine(line);
        }

        void Try(string what, Action action)
        {
            try { action(); }
            catch (Exception e) { Log($"{what} failed: {e}"); }
        }

        void Finish(string result, string message)
        {
            Log(message);
            Show(result + ": " + message);
            File.WriteAllText(Path.Combine(runDir, "log.txt"), log.ToString());
            File.WriteAllText(Path.Combine(runDir, "done.json"),
                $"{{\"result\":\"{result}\",\"message\":\"{message}\",\"utc\":\"{DateTime.UtcNow:o}\"}}");
            if (ArgI("quit", 1) != 0) StartCoroutine(QuitSoon());
        }

        IEnumerator QuitSoon()
        {
            yield return new WaitForSeconds(2f);
            Application.Quit();
        }

        string Arg(string key, string fallback) => args.TryGetValue(key, out string v) && v.Length > 0 ? v : fallback;
        int ArgI(string key, int fallback) => int.TryParse(Arg(key, ""), NumberStyles.Integer, CultureInfo.InvariantCulture, out int v) ? v : fallback;
        float ArgF(string key, float fallback) => float.TryParse(Arg(key, ""), NumberStyles.Float, CultureInfo.InvariantCulture, out float v) ? v : fallback;

        static readonly string[] KnownArgs =
        {
            "mode", "preset", "rgb", "streams", "main_owner", "width", "height", "fps", "bitrate",
            "duration", "repeat", "session", "discard", "phase", "rendered", "imu", "headrate", "target", "text", "cues", "quit",
            "live", "live_width", "live_height", "raw", "hold_live",
        };

        // adb shell am start ... -e key value passes string extras.
        static Dictionary<string, string> ReadIntentExtras()
        {
            var result = new Dictionary<string, string>();
#if UNITY_ANDROID && !UNITY_EDITOR
            using (var player = new AndroidJavaClass("com.unity3d.player.UnityPlayer"))
            using (AndroidJavaObject activity = player.GetStatic<AndroidJavaObject>("currentActivity"))
            using (AndroidJavaObject intent = activity.Call<AndroidJavaObject>("getIntent"))
            {
                foreach (string key in KnownArgs)
                {
                    string value = intent.Call<string>("getStringExtra", key);
                    if (!string.IsNullOrEmpty(value)) result[key] = value;
                }
            }
#endif
            return result;
        }
    }
}
