using System;
using UnityEngine;
using UnityEngine.XR.OpenXR.NativeTypes;

namespace Ml2Rec
{
    /// <summary>
    /// Calls Recorder.WriteFrame once per frame, records the app's pauses and focus, keeps the headset awake while it
    /// records, and stops the recording when the app quits (in OnApplicationQuit, waiting at most 10 s for a stalled disk,
    /// without Dispose). Its events come on the main thread, from its Update. Destroying it does not stop the recording.
    /// </summary>
    [DefaultExecutionOrder(-1000)]
    public sealed class RecorderDriver : MonoBehaviour
    {
        /// <summary>
        /// The recorder it drives; null for none. Set it to the next recording's recorder at any time; a stopped or
        /// disposed one left here is safe, and nothing is done with it.
        /// </summary>
        public Recorder Recorder;

        /// <summary>
        /// Optional persistent camera, with or without a recorder. The driver never keeps the screen on
        /// for the camera alone. If disabled while paused, call LiveCamera.Resume on return.
        /// </summary>
        public LiveCamera LiveCamera;

        /// <summary>A new gaze sample, at most once per frame: the newest.</summary>
        public event Action<GazeSample> GazeArrived;

        /// <summary>
        /// A stream's state changed: its label, the state before and the state now. Checked once a second. A stream with no
        /// sample long after the start goes from Waiting to Late.
        /// </summary>
        public event Action<string, StreamState, StreamState> StreamChanged;

        /// <summary>
        /// A sleep of the headset ended the recording: its file is closed, and says so. On the main thread, after the
        /// resume. A pause without a sleep is a gap in the same file instead. Without SleepEnd.Resumed the recorder has
        /// stopped; with it, spans begun before stay open in the file before, and EndSpan refuses them.
        /// </summary>
        public event Action<SleepEnd> EndedBySleep;

        /// <summary>
        /// A fault ended the recording: free storage fell under 128 MiB. The core stopped capture at once; the
        /// recorder stopped on the next frame or during sleep hand-over (in place of EndedBySleep), its file is
        /// closed, and session.json says "ended_by_fault". On the main thread.
        /// </summary>
        public event Action<FaultEnd> Faulted;

        /// <summary>
        /// The headset is hot: Android's thermal status, read every 5 s by the device_status stream, rose to 2
        /// (moderate) or above, or changed while there. 5 is an emergency, 6 a shutdown. The recording goes on; the
        /// events stream has the same as "thermal_alert" and "thermal_emergency". Checked once a second.
        /// </summary>
        public event Action<int> ThermalAlert;

        /// <summary>The platform signalled low memory; the recorder also records a "low_memory" state event.</summary>
        public event Action LowMemory;

        // The core's thresholds: the events stream tells the same changes.
        const int WarnThermalStatus = 2;
        long lastGazeNs;
        double nextCheck;
        int alertedThermal = -1;
        bool appPaused;
        bool xrPaused;  // the pause began at an OpenXR state that stops the session
        bool liveCamXrPaused;
        LiveCamera liveCamOf;
        StreamState[] states = Array.Empty<StreamState>();
        Recorder statesOf;  // the recorder that states and lastGazeNs are of
        bool keepingAwake;
        int sleepTimeoutBefore;

        void Update()
        {
            Recorder r = Recorder;
            KeepAwake(r != null && r.IsRunning);
            TrackLiveCamera();
            if (r == null) return;
            if (!ReferenceEquals(r, statesOf))
            {
                // The next recording's: nothing it says is compared with the last one's.
                statesOf = r;
                states = Array.Empty<StreamState>();
                lastGazeNs = 0;
                nextCheck = 0;
                alertedThermal = -1;
                xrPaused = false;
            }
            if (r.TakeSleepEnd(out SleepEnd end))
            {
                EndedBySleep?.Invoke(end);
                if (!ReferenceEquals(Recorder, r)) return;
            }
            if (r.TakeFaultEnd(out FaultEnd fault))
            {
                Faulted?.Invoke(fault);
                if (!ReferenceEquals(Recorder, r)) return;
            }
            r.WriteFrame();
            if (GazeArrived != null && r.TryGetLatestGaze(out GazeSample gaze) && gaze.TNs != lastGazeNs)
            {
                lastGazeNs = gaze.TNs;
                GazeArrived?.Invoke(gaze);
                if (!ReferenceEquals(Recorder, r)) return;
            }
            if (r.IsRunning && Time.realtimeSinceStartupAsDouble >= nextCheck)
            {
                nextCheck = Time.realtimeSinceStartupAsDouble + 1;
                if (StreamChanged != null) CheckStreams(r);
                if (!ReferenceEquals(Recorder, r) || !r.IsRunning) return;
                if (ThermalAlert != null) CheckThermal(r);
            }
        }

        void TrackLiveCamera()
        {
            if (ReferenceEquals(liveCamOf, LiveCamera)) return;
            liveCamOf = LiveCamera;
            liveCamXrPaused = false;
        }

        void CheckThermal(Recorder r)
        {
            if (!r.TryGetDeviceStatus(out DeviceStatus status) || status.ThermalStatus < 0) return;
            int now = status.ThermalStatus;
            if (now < WarnThermalStatus)
            {
                alertedThermal = -1;
            }
            else if (now != alertedThermal)
            {
                alertedThermal = now;
                ThermalAlert?.Invoke(now);
            }
        }

        void CheckStreams(Recorder r)
        {
            int count = r.StreamCount;
            if (states.Length != count) states = new StreamState[count];
            for (int i = 0; i < count; ++i)
            {
                if (!ReferenceEquals(Recorder, r) || !r.IsRunning) return;
                StreamState before = states[i], now = r.GetStats(i).State;
                states[i] = now;
                if (now != before) StreamChanged?.Invoke(r.GetLabel(i), before, now);
            }
        }

        // A sleep ends the recording, and the headset goes to sleep by itself after a while (Settings > Display). Holds a
        // screen wake lock, with no permission; a sleep forced with the power button still comes.
        void KeepAwake(bool recording)
        {
            if (recording == keepingAwake) return;
            keepingAwake = recording;
            if (recording)
            {
                sleepTimeoutBefore = Screen.sleepTimeout;
                Screen.sleepTimeout = SleepTimeout.NeverSleep;
            }
            else
            {
                Screen.sleepTimeout = sleepTimeoutBefore;
            }
        }

        void OnEnable()
        {
            XrSessionEvents.Changed += OnXrSessionStateChanged;
            Application.lowMemory += OnLowMemory;
        }

        void OnDisable()
        {
            XrSessionEvents.Changed -= OnXrSessionStateChanged;
            Application.lowMemory -= OnLowMemory;
            appPaused = false;
            xrPaused = false;
            liveCamXrPaused = false;
            liveCamOf = null;
            KeepAwake(false);
        }

        internal void OnLowMemory()
        {
            Debug.LogWarning("ml2rec: platform low-memory signal received");
            Recorder?.NoteState("low_memory");
            LowMemory?.Invoke();
        }

        // OpenXR's names, as XR_SESSION_STATE_* has them.
        static readonly string[] XrStateNames =
            { "unknown", "idle", "ready", "synchronized", "visible", "focused", "stopping", "loss_pending", "exiting" };

        static string XrStateName(int state) =>
            state >= 0 && state < XrStateNames.Length ? XrStateNames[state] : state.ToString(System.Globalization.CultureInfo.InvariantCulture);

        // Every OpenXR session state is journalled. On ML2 they can come before OnApplicationPause or without it,
        // for system menus for example. App pause and OpenXR stop are tracked separately so neither ends the other:
        // a pause that OpenXR began (stopping, loss_pending or exiting) ends at synchronized, visible or focused,
        // and the recorder resumes once both pauses have ended.
        void OnXrSessionStateChanged(int oldState, int newState)
        {
            Recorder?.NoteState("xr_session_state",
                $"{{\"state\": \"{XrStateName(newState)}\", \"before\": \"{XrStateName(oldState)}\"}}");
            TrackLiveCamera();
            var state = (XrSessionState)newState;
            if (state == XrSessionState.Stopping || state == XrSessionState.LossPending ||
                state == XrSessionState.Exiting)
            {
                xrPaused = true;
                liveCamXrPaused = LiveCamera != null;
                PauseBoth();
            }
            else if (state == XrSessionState.Synchronized || state == XrSessionState.Visible ||
                     state == XrSessionState.Focused)
            {
                bool resumeRecorder = xrPaused, resumeCamera = liveCamXrPaused;
                xrPaused = false;
                liveCamXrPaused = false;
                if (!appPaused) ResumeBoth(resumeRecorder, resumeCamera);
            }
        }

        void OnApplicationPause(bool paused)
        {
            TrackLiveCamera();
            appPaused = paused;
            if (paused)
            {
                PauseBoth();
            }
            else
            {
                ResumeBoth(!xrPaused, !liveCamXrPaused);
            }
        }

        void PauseBoth()
        {
            try { Recorder?.Pause(); }
            finally { LiveCamera?.Pause(); }
        }

        void ResumeBoth(bool resumeRecorder, bool resumeCamera)
        {
            try
            {
                if (resumeRecorder) Recorder?.Resume();
            }
            finally
            {
                if (resumeCamera) LiveCamera?.Resume();
            }
        }

        void OnApplicationFocus(bool focused) => Recorder?.NoteState(focused ? "focus_gained" : "focus_lost");

        // Without it session.json stays "recording". Unity does not call it when the system kills the app.
        void OnApplicationQuit()
        {
            try
            {
                Recorder?.StopForQuit();
            }
            finally
            {
                LiveCamera?.StopForQuit();
            }
        }
    }
}
