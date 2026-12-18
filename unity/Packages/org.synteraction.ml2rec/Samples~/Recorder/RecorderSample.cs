using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using UnityEngine;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// A recorder app in one component: choose what to record, ask for its permissions, start, stop or discard, and
    /// watch the streams. RecorderPanel draws the panel; the code here is the ml2rec API.
    /// </summary>
    [RequireComponent(typeof(RecorderPanel))]
    public sealed class RecorderSample : MonoBehaviour
    {
        // An app sets these from its study protocol. Recorder.Start throws without them: the library never assumes
        // consent.
        [Header("Consent")]
        [Tooltip("Obtained when the people recorded agreed; NotRequired for a test without participants.")]
        [SerializeField] Consent consent = Consent.NotRequired;
        [Tooltip("The protocol the recording belongs to. The file keeps it.")]
        [SerializeField] string protocolId = "ml2rec-sample";

        [Header("Recording")]
        [Tooltip("Offered after the registry's presets.")]
        [SerializeField] RecordingConfigAsset[] configs = Array.Empty<RecordingConfigAsset>();
        [Tooltip("Ends the name of each recording's folder.")]
        [SerializeField] string label = "sample";

        [Tooltip("Keep CV open between recordings. Requests camera permission at startup.")]
        [SerializeField] bool persistentCamera;

        LiveCamera liveCamera;
        RecorderPanel panel;
        RecorderDriver driver;
        ConfigChoices choices;
        int choice;
        ResolvedConfig resolved;
        // The recording, or the last one until the next starts, so that Discard can still delete it.
        Recorder recorder;
        // A recording whose start is under way. It becomes `recorder` once started: Look reads what is made then.
        Recorder startingRecorder;
        // Asking for permissions, or stopping.
        bool busy;
        double startedAt, lastRecordedAt, nextLook, nextCommand;
        string recordedName;

        // What Look reads of the recording's streams; made when it starts, so that looking allocates little.
        string[] labels = Array.Empty<string>();
        StreamStats[] stats = Array.Empty<StreamStats>();
        // When Look last saw each stream not waiting for a sample: since about then it waits.
        double[] waitingSince = Array.Empty<double>();
        // Each stream's dropped samples, then each stream's written samples, then the bytes written.
        double[] counters = Array.Empty<double>();
        double[] droppedLastMinute = Array.Empty<double>();
        double[] writtenLastMinute = Array.Empty<double>();
        MinuteWindow window;
        readonly List<Problem> problems = new List<Problem>();
        double bytesWritten;

        // For the performance card, and kept only while it is shown: the frame rate, the main thread's mean time and the
        // worst WriteFrame of each half second, the data rate of each 2 s, and the managed heap.
        readonly History frameRates = new History(30), cpuMs = new History(30), writeFrameMs = new History(30);
        readonly History dataRates = new History(30);
        readonly MinuteWindow heapWindow = new MinuteWindow(1);
        readonly double[] heap = new double[1];
        readonly FrameTiming[] timings = new FrameTiming[1];
        double worstWriteFrameMs, cpuMsSum, estimatedBytesPerSecond, cardSince;
        int frames, cpuFrames;
        bool cardWasShown;

        bool Recording => recorder != null && recorder.IsRunning;

        void Awake()
        {
            panel = GetComponent<RecorderPanel>();
            // Calls Recorder.WriteFrame once per frame, records pauses and focus, keeps the headset awake while it records,
            // and checks the streams once a second.
            driver = gameObject.AddComponent<RecorderDriver>();
            driver.StreamChanged += OnStreamChanged;
            driver.EndedBySleep += OnEndedBySleep;
            driver.Faulted += OnFaulted;
            driver.ThermalAlert += status => Say($"The headset is hot (thermal status {status}); the recording goes on.", status >= 5);
            AdbCommandReceiver.Listen();
            choices = new ConfigChoices(RecordingConfig.Presets, configs);
            var names = new string[choices.Count];
            for (int i = 0; i < names.Length; ++i) names[i] = choices.Name(i);
            panel.ShowPresets(names);
            panel.PresetChosen += Choose;
            panel.RecordPressed += () => StartRecording(label, "panel");
            panel.StopPressed += StopRecording;
            panel.DiscardPressed += Discard;
            panel.ShowConsent(ConsentText());
            panel.ShowSession(SessionText());
        }

        // After RecorderPanel's Awake, which empties the panel.
        void Start()
        {
            Choose(0);
            if (persistentCamera) StartCoroutine(StartCamera());
        }

        IEnumerator StartCamera()
        {
            busy = true;
            panel.ShowLiveCamera(LiveCameraState.Idle);
            panel.ShowSign("ASKING");
            var permission = new TaskCompletionSource<bool>();
            Permissions.Request(new[] { Permissions.Camera }, g => permission.SetResult(g.Contains(Permissions.Camera)));
            while (!permission.Task.IsCompleted) yield return null;
            Task<Status> start;
            try
            {
                if (!permission.Task.Result) throw new InvalidOperationException("Camera permission denied.");
                panel.ShowSign("STARTING");
                driver.LiveCamera = liveCamera = new LiveCamera();
                start = liveCamera.StartAsync();
            }
            catch (Exception e)
            {
                StartCoroutine(CameraFailed(e));
                yield break;
            }
            while (!start.IsCompleted) yield return null;
            if (start.IsFaulted)
            {
                StartCoroutine(CameraFailed(start.Exception.GetBaseException()));
                yield break;
            }
            busy = false;
            panel.ShowSign("READY");
        }

        IEnumerator CameraFailed(Exception error)
        {
            panel.ShowLiveCamera(LiveCameraState.Failed);
            Say("Live camera unavailable: " + error.Message, true);
            driver.LiveCamera = null;
            if (liveCamera != null)
            {
                Task stop = liveCamera.StopAsync();
                while (!stop.IsCompleted) yield return null;
                if (stop.IsFaulted) Debug.LogException(stop.Exception.GetBaseException());
                liveCamera.Dispose();
                liveCamera = null;
            }
            busy = false;
            panel.ShowSign("READY");
        }

        void Update()
        {
            double now = Time.realtimeSinceStartupAsDouble;
            if (Recording) lastRecordedAt = now;
            if (panel.CardShown) Measure();
            panel.Enable(!Recording && !busy, !Recording && !busy && resolved != null, Recording && !busy, recorder != null && !busy);
            panel.ShowRecording(Recording, now - startedAt);
            if (driver.LiveCamera != null) panel.ShowLiveCamera(driver.LiveCamera.State);
            if (now >= nextLook)
            {
                nextLook = now + 0.5;
                if (recorder != null)
                    Look();
                else if (panel.CardShown)
                    ShowCard(now, false, null, null, 0);
                else
                    cardWasShown = false;
            }
            if (now >= nextCommand)
            {
                nextCommand = now + 0.5;
                TakeAdbCommand();
            }
        }

        // adb shell am broadcast -a org.synteraction.ml2rec.COMMAND -p <package> --es ml2rec_cmd start --es preset cv_mr
        // (tools/device/sample.sh). It reaches the running app without pausing it.
        void TakeAdbCommand()
        {
            if (!AdbCommandReceiver.TryTake(out AdbCommand command, out string error))
            {
                if (error != null) Say(error, true);
                return;
            }
            switch (command.What)
            {
                case AdbCommand.Kind.Start:
                    int index = command.Preset == null ? choice : choices.IndexOf(command.Preset);
                    if (index < 0)
                    {
                        Say($"Not started: no preset or config asset is named {command.Preset}.", true);
                        break;
                    }
                    if (!Recording && !busy) Choose(index);
                    StartRecording(command.Label ?? label, "adb");
                    break;
                case AdbCommand.Kind.Stop:
                    StopRecording();
                    break;
                case AdbCommand.Kind.Discard:
                    Discard();
                    break;
            }
        }

        void Choose(int index)
        {
            choice = (index % choices.Count + choices.Count) % choices.Count;
            try
            {
                resolved = choices.Config(choice).Resolve();
                // How long the free storage lasts at this rate; little of it is a warning.
                long free = Storage.FreeBytes(Application.persistentDataPath);
                string room = ConfigChoices.Room(free, resolved.BytesPerSecond, out bool low);
                string warnings = string.Join("\n", resolved.Warnings);
                if (low) warnings = warnings.Length == 0 ? $"Only {room}." : $"Only {room}.\n{warnings}";
                string facts = ConfigChoices.Facts(resolved, low ? null : room);
                panel.ShowChoice(choice, ConfigChoices.Summary(resolved), ConfigChoices.Rate(resolved), facts, warnings);
            }
            catch (Exception e)
            {
                // A ConfigException lists every mistake.
                resolved = null;
                panel.ShowChoice(choice, "Cannot be recorded", null, null, e.Message);
            }
            if (recorder != null) return;
            // Until there is a recording to list, Details lists what this configuration records, and why: the resolver adds
            // what is in every recording and what other streams and outputs need (ResolvedConfig.Added).
            IReadOnlyList<string> planned = resolved?.Streams ?? Array.Empty<string>();
            panel.ShowStreams(choices.Name(choice) + " records", planned);
            for (int i = 0; i < planned.Count; ++i) panel.ShowStream(i, Lamp.Off, ConfigChoices.Why(resolved, planned[i]));
        }

        void StartRecording(string sessionLabel, string by)
        {
            if (Recording || busy)
            {
                Say(Recording ? "Already recording." : "Wait: the permissions or a stop are under way.", false);
                return;
            }
            if (resolved == null)
            {
                Say("Choose a configuration that can be recorded.", true);
                return;
            }
            StartCoroutine(Record(resolved, choices.Name(choice), sessionLabel, by));
        }

        IEnumerator Record(ResolvedConfig config, string configName, string sessionLabel, string by)
        {
            busy = true;
            // The answer comes on Android's thread; the coroutine waits for it.
            HashSet<string> granted = null;
            Permissions.Request(config.Permissions, g => granted = g);
            bool asked = granted == null;
            Say("", false);
            if (asked) panel.ShowSign("ASKING");
            while (granted == null) yield return null;
            var denied = new List<string>();
            foreach (string permission in config.Permissions)
                if (!granted.Contains(permission)) denied.Add(ConfigChoices.PermissionName(permission));
            if (denied.Count > 0)
            {
                busy = false;
                panel.ShowSign("READY");
                Say($"Not started: permission denied for {string.Join(", ", denied)}. Allow it in Settings > Apps, or with adb shell pm grant.", true);
                yield break;
            }
            // The eye tracker starts a moment after its permission is granted.
            panel.ShowSign("STARTING");
            if (asked)
                yield return new WaitForSeconds(1);
            yield return Begin(config, configName, sessionLabel, by);
        }

        IEnumerator Begin(ResolvedConfig config, string configName, string sessionLabel, string by)
        {
            driver.Recorder = null;
            recorder?.Dispose();
            recorder = null;
            Task<Status> startTask;
            try
            {
                startingRecorder = new Recorder();
                startingRecorder.SetConsent(consent, protocolId);
                startingRecorder.Configure(config);
                startTask = startingRecorder.StartSessionAsync(Path.Combine(Application.persistentDataPath, "recordings"), sessionLabel);
                // Quit must wait for a pending attachment before closing CV.
                if (liveCamera != null) driver.Recorder = startingRecorder;
            }
            catch (Exception e)
            {
                busy = false;
                panel.ShowSign("READY");
                Say("Not started: " + e.Message, true);
                startingRecorder?.Dispose();
                startingRecorder = null;
                yield break;
            }
            while (!startTask.IsCompleted) yield return null;
            Recorder started = startingRecorder;
            startingRecorder = null;
            busy = false;
            panel.ShowSign("READY");
            if (startTask.IsFaulted)
            {
                Say("Not started: " + startTask.Exception.GetBaseException().Message, true);
                driver.Recorder = null;
                started.Dispose();
                yield break;
            }
            recorder = started;
            Status status = startTask.Result;
            Debug.Log("[ml2rec sample] Recording into " + recorder.FolderPath);
            Say(status == Status.Ok ? "" : $"Recording, but a stream did not start: {status}", status != Status.Ok);
            recorder.Mark("recording_started", $"{{\"by\": \"{by}\"}}");
            driver.Recorder = recorder;
            startedAt = lastRecordedAt = Time.realtimeSinceStartupAsDouble;
            recordedName = configName;
            labels = new string[recorder.StreamCount];
            for (int i = 0; i < labels.Length; ++i) labels[i] = recorder.GetLabel(i);
            stats = new StreamStats[labels.Length];
            waitingSince = new double[labels.Length];
            counters = new double[2 * labels.Length + 1];
            droppedLastMinute = new double[labels.Length];
            writtenLastMinute = new double[labels.Length];
            window = new MinuteWindow(counters.Length);
            estimatedBytesPerSecond = config.BytesPerSecond;
            // The card's frame rate and main-thread time go on across the start, to show what recording costs the app.
            writeFrameMs.Clear();
            dataRates.Clear();
            panel.ShowStreams("Streams", labels);
            panel.ShowLastRecording(null, null, default);
            panel.ShowSession(SessionText());
        }

        void StopRecording()
        {
            if (!Recording || busy)
            {
                Say(busy ? "Wait: the permissions or a stop are under way." : "Not recording.", false);
                return;
            }
            StartCoroutine(Finish(recorder.StopAsync(), false));
        }

        void Discard()
        {
            if (recorder == null || busy)
            {
                Say(busy ? "Wait: the permissions or a stop are under way." : "Nothing to discard.", false);
                return;
            }
            StartCoroutine(Finish(recorder.DiscardAsync(), true));
        }

        // Stop and discard run on a background thread, so the app keeps drawing.
        IEnumerator Finish(Task stopping, bool discarded)
        {
            busy = true;
            Say("", false);
            panel.ShowSign(discarded ? "DELETING" : "SAVING");
            while (!stopping.IsCompleted) yield return null;
            busy = false;
            panel.ShowSign("READY");
            Look();
            if (stopping.IsFaulted)
                Say("The stop failed: " + stopping.Exception.GetBaseException().Message, true);
            else
                Say(discarded ? "Discarded: the recording and its folder are deleted." : "", false);
            if (!discarded)
            {
                Debug.Log("[ml2rec sample] Saved in " + recorder.FolderPath);
                ShowSaved();
                // The storage the recording took.
                Choose(choice);
                yield break;
            }
            driver.Recorder = null;
            recorder.Dispose();
            recorder = null;
            labels = Array.Empty<string>();
            stats = Array.Empty<StreamStats>();
            waitingSince = Array.Empty<double>();
            panel.ShowWriter(Lamp.Off, "not writing");
            panel.Card.Clear();
            cardWasShown = false;
            panel.ShowLastRecording(null, null, default);
            panel.ShowSession(SessionText());
            Choose(choice);
        }

        int BytesCounter => 2 * stats.Length;

        // Twice a second: each stream's counters, how far the file's writer is behind and what the device says. While
        // recording, the panel shows only what is wrong; Details shows all of it.
        void Look()
        {
            bytesWritten = 0;
            double now = Time.realtimeSinceStartupAsDouble;
            for (int i = 0; i < stats.Length; ++i)
            {
                if (!Problems.Waits(stats[i].State)) waitingSince[i] = now;
                stats[i] = recorder.GetStats(i);
                counters[i] = stats[i].FramesDropped;
                counters[stats.Length + i] = stats[i].FramesWritten;
                bytesWritten += stats[i].BytesWritten;
            }
            int bytes = BytesCounter;
            counters[bytes] = bytesWritten;
            bool stepped = window.Add(now, counters);
            for (int i = 0; i < stats.Length; ++i)
            {
                droppedLastMinute[i] = window.Change(i);
                writtenLastMinute[i] = window.Change(stats.Length + i);
            }
            double bytesPerSecond = window.Seconds > 0 ? window.Change(bytes) / window.Seconds : 0;
            Health? health = recorder.TryGetHealth(out Health h) ? h : (Health?)null;
            DeviceStatus? device = recorder.TryGetDeviceStatus(out DeviceStatus d) ? d : (DeviceStatus?)null;

            int ok = Problems.Find(labels, stats, droppedLastMinute, writtenLastMinute, now - startedAt, health, recorder.FileFailed, device,
                bytesPerSecond, problems, out int starting);
            panel.ShowHealth(problems, ok, starting, Readout.Size(bytesWritten) + " · " + recordedName);
            for (int i = 0; i < stats.Length; ++i)
            {
                bool dropping = Problems.Dropping(droppedLastMinute[i], writtenLastMinute[i]);
                panel.ShowStream(i, Lamps.ForStream(stats[i].State, dropping), Lamps.StreamText(stats[i], dropping));
            }
            panel.ShowWriter(Lamps.ForWriter(health, recorder.FileFailed), Lamps.WriterText(health, recorder.FileFailed));
            if (panel.CardShown)
                ShowCard(now, stepped, health, device, bytesPerSecond);
            else
                cardWasShown = false;
        }

        // Each frame while the card is shown: the frame, the main thread's time and what WriteFrame took.
        void Measure()
        {
            ++frames;
            if (Recording) worstWriteFrameMs = Math.Max(worstWriteFrameMs, recorder.LastWriteFrameMs);
            // While recording, Recorder.WriteFrame has captured this frame's timings (RecorderDriver runs before this
            // script), and the sample reads that capture, so that a frame's timings are captured once.
            if (!Recording) FrameTimingManager.CaptureFrameTimings();
            if (FrameTimingManager.GetLatestTimings(1, timings) > 0 && timings[0].cpuMainThreadFrameTime > 0)
            {
                cpuMsSum += timings[0].cpuMainThreadFrameTime;
                ++cpuFrames;
            }
        }

        // The app's frame rate and main-thread time, what recording costs it (Recorder.LastWriteFrameMs, the data rate,
        // the writer's backlog, drops, the managed heap) and how the headset holds up (Recorder.TryGetDeviceStatus).
        // Without a recording, only the app's rows have something to show.
        void ShowCard(double now, bool stepped, Health? health, DeviceStatus? device, double bytesPerSecond)
        {
            if (!cardWasShown)
            {
                // Turned on since the last look: the graphs start afresh.
                cardWasShown = true;
                frameRates.Clear();
                cpuMs.Clear();
                writeFrameMs.Clear();
                dataRates.Clear();
                heapWindow.Clear();
            }
            else
            {
                frameRates.Add((float)(frames / (now - cardSince)));
                if (cpuFrames > 0) cpuMs.Add((float)(cpuMsSum / cpuFrames));
                if (Recording) writeFrameMs.Add((float)worstWriteFrameMs);
            }
            frames = cpuFrames = 0;
            worstWriteFrameMs = cpuMsSum = 0;
            cardSince = now;
            heap[0] = GC.GetTotalMemory(false);
            heapWindow.Add(now, heap);

            PerformanceCard card = panel.Card;
            card.ShowFrameRate(frameRates);
            card.ShowCpu(cpuMs);
            card.ShowRecorder(writeFrameMs);
            card.ShowHeap((long)heap[0], heapWindow.Seconds >= 10 ? heapWindow.Change(0) / heapWindow.Seconds * 60 : double.NaN);
            if (recorder == null) return;
            if (stepped && window.LastStepSeconds > 0) dataRates.Add((float)(window.LastStep(BytesCounter) / window.LastStepSeconds));
            card.ShowDataRate(dataRates, estimatedBytesPerSecond);
            card.ShowWriter(health, recorder.FileFailed);
            double dropped = 0;
            int most = 0;
            for (int i = 0; i < droppedLastMinute.Length; ++i)
            {
                dropped += droppedLastMinute[i];
                if (droppedLastMinute[i] > droppedLastMinute[most]) most = i;
            }
            card.ShowDrops(dropped, dropped > 0 ? labels[most] : null);
            card.ShowStorage(device?.FreeStorageBytes ?? -1, bytesPerSecond);
            card.ShowBattery(device);
        }

        // What was saved, the folder it is in, and how it went, from the streams' counters at the end. BytesWritten counts
        // the records before compression: about the size of the file.
        void ShowSaved()
        {
            string saved = $"Saved {Readout.Duration(lastRecordedAt - startedAt)}, about {Readout.Size(bytesWritten)}";
            panel.ShowLastRecording(saved, Path.GetFileName(recorder.FolderPath), Problems.Verdict(labels, stats, recorder.FileFailed, waitingSince, lastRecordedAt));
        }

        string ConsentText() => $"Consent {(consent == Consent.Obtained ? "obtained" : "not required")}, protocol {protocolId}";

        string SessionText()
        {
            string text = ConsentText();
            if (recorder?.FolderPath == null) return text;
            // The app's files folder is long, and the same for every recording: tools/device/sample.sh pull finds it.
            string folder = recorder.FolderPath.StartsWith(Application.persistentDataPath)
                ? recorder.FolderPath.Substring(Application.persistentDataPath.Length).TrimStart('/')
                : recorder.FolderPath;
            return text + "\nIn the app's files: " + folder;
        }

        // Look does not run during a pause, while the clock goes on: a stream that still waits starts its wait again.
        void OnApplicationPause(bool paused)
        {
            if (paused) return;
            double now = Time.realtimeSinceStartupAsDouble;
            for (int i = 0; i < waitingSince.Length; ++i) waitingSince[i] = now;
        }

        void OnStreamChanged(string stream, StreamState before, StreamState now)
        {
            Debug.Log($"[ml2rec sample] {stream}: {before} -> {now}");
        }

        // A pause, for the home menu for example, is a gap in the recording, which goes on. A sleep of the headset ends it.
        void OnEndedBySleep(SleepEnd end)
        {
            if (recorder == null) return;
            string how = end.Resumed ? "it goes on in the next file" : "it is saved";
            Say($"A sleep of {end.AsleepS:F0} s ended the recording; {how}.", false);
            Look();
            if (!end.Resumed) ShowSaved();
        }

        // Free storage ran out: the recorder has stopped, and the file says why.
        void OnFaulted(FaultEnd end)
        {
            if (recorder == null) return;
            Say(end.Closed ? "Free storage ran out, so the recording ended; it is saved." : "Free storage ran out, and the recording could not be saved whole.", true);
            Look();
            if (end.Closed) ShowSaved();
        }

        // Stops a recording that still runs, and frees the session. Unity does not call it when Android kills the app.
        void OnDestroy()
        {
            try
            {
                if (driver != null) driver.Recorder = null;
                // Waits for a start under way.
                startingRecorder?.Dispose();
                recorder?.Dispose();
            }
            catch (Exception e)
            {
                Debug.LogException(e);
            }
            finally
            {
                if (driver != null) driver.LiveCamera = null;
                liveCamera?.Dispose();
            }
        }

        void Say(string message, bool problem)
        {
            if (!string.IsNullOrEmpty(message)) Debug.Log("[ml2rec sample] " + message);
            panel.Say(message, problem);
        }
    }
}
