using System;
using UnityEngine;
using UnityEngine.UI;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// A card at the top right of the wearer's view, for developers: the app's frame rate and main-thread time, what
    /// recording costs it, and the headset's storage and battery. It is off until the panel turns it on; RecorderSample
    /// fills it twice a second while it is on, and does nothing for it while it is off.
    /// </summary>
    public sealed class PerformanceCard : MonoBehaviour
    {
        /// <summary>The most the main thread may spend on recording, in milliseconds a frame.</summary>
        public const float BudgetMs = 0.5f;

        const double Megabyte = 1024 * 1024;

        [Tooltip("Unity's frames each half second.")]
        [SerializeField] Text frameRate;
        [SerializeField] LineGraph frameRateGraph;
        [Tooltip("The main thread's time a frame (FrameTiming.cpuMainThreadFrameTime), the mean of each half second.")]
        [SerializeField] Text cpu;
        [SerializeField] LineGraph cpuGraph;
        [Tooltip("The worst Recorder.WriteFrame of each half second, under a line at the budget.")]
        [SerializeField] Text recorder;
        [SerializeField] LineGraph recorderGraph;
        [Tooltip("The bytes written each 2 s, under a line at the registry's estimate.")]
        [SerializeField] Text dataRate;
        [SerializeField] LineGraph dataRateGraph;
        [SerializeField] Text backlog;
        [Tooltip("A bar whose width, as a share of its parent's, is the writer's backlog against the size from which video is dropped.")]
        [SerializeField] Image backlogBar;
        [SerializeField] Text drops;
        [SerializeField] Text heap;
        [SerializeField] Text storage;
        [SerializeField] Text battery;

        /// <summary>Shows that nothing is known: when it is turned on, and after a discard.</summary>
        public void Clear()
        {
            frameRate.text = cpu.text = recorder.text = dataRate.text = backlog.text = drops.text = "–";
            heap.text = storage.text = battery.text = "–";
            recorder.color = Palette.Full;
            frameRateGraph.Show(null, 0, 0);
            cpuGraph.Show(null, 0, 0);
            recorderGraph.Show(null, 0, 0);
            dataRateGraph.Show(null, 0, 0);
            backlogBar.rectTransform.anchorMax = new Vector2(0, 1);
        }

        /// <summary>The frames Unity drew in each half second, as a rate.</summary>
        public void ShowFrameRate(History framesPerSecond)
        {
            frameRate.text = framesPerSecond.Count > 0 ? FrameRate(framesPerSecond[framesPerSecond.Count - 1]) : "–";
            frameRateGraph.Show(framesPerSecond, framesPerSecond.Max() * 1.1f, 0);
        }

        /// <summary>The main thread's time a frame, the mean of each half second, in milliseconds.</summary>
        public void ShowCpu(History meanMs)
        {
            cpu.text = meanMs.Count > 0 ? Cpu(meanMs[meanMs.Count - 1]) : "–";
            cpuGraph.Show(meanMs, meanMs.Max() * 1.1f, 0);
        }

        /// <summary>The worst WriteFrame of each half second, in milliseconds.</summary>
        public void ShowRecorder(History worstMs)
        {
            float latest = worstMs.Count > 0 ? worstMs[worstMs.Count - 1] : 0;
            recorder.text = worstMs.Count > 0 ? RecorderCost(latest) : "–";
            recorder.color = latest > BudgetMs ? Palette.Amber : Palette.Full;
            // A fixed scale of twice the budget keeps its line half way up.
            recorderGraph.Show(worstMs, 2 * BudgetMs, BudgetMs);
        }

        /// <summary>The data rate of each 2 s, and the rate the registry estimated for the configuration.</summary>
        public void ShowDataRate(History bytesPerSecond, double estimate)
        {
            dataRate.text = bytesPerSecond.Count > 0 ? Readout.Rate(bytesPerSecond[bytesPerSecond.Count - 1]) : "–";
            float top = Mathf.Max(bytesPerSecond.Max(), (float)estimate) * 1.25f;
            dataRateGraph.Show(bytesPerSecond, top, (float)estimate);
        }

        /// <summary>The writer's backlog; null when it is not known.</summary>
        public void ShowWriter(Health? health, bool fileFailed)
        {
            backlog.text = Backlog(health);
            float share = health is Health h && h.WriterLimitBytes > 0 ? Mathf.Clamp01((float)h.WriterBacklogBytes / h.WriterLimitBytes) : 0;
            backlogBar.rectTransform.anchorMax = new Vector2(share, 1);
            Lamp lamp = Lamps.ForWriter(health, fileFailed);
            backlogBar.color = lamp == Lamp.Red || lamp == Lamp.Orange ? Palette.Of(lamp) : Palette.Half;
        }

        public void ShowDrops(double inLastMinute, string most) => drops.text = Drops(inLastMinute, most);

        public void ShowHeap(long bytes, double bytesPerMinute) => heap.text = Heap(bytes, bytesPerMinute);

        public void ShowStorage(long freeBytes, double bytesPerSecond) => storage.text = Storage(freeBytes, bytesPerSecond);

        public void ShowBattery(DeviceStatus? device) => battery.text = Battery(device);

        public static string FrameRate(float framesPerSecond) => FormattableString.Invariant($"{framesPerSecond:F0} fps");

        public static string Cpu(float ms) => FormattableString.Invariant($"{ms:F1} ms");

        public static string RecorderCost(float ms) => FormattableString.Invariant($"{ms:F2} of {BudgetMs:0.0} ms");

        public static string Backlog(Health? health) => health is Health h
            ? FormattableString.Invariant($"{h.WriterBacklogBytes / Megabyte:F0} / {h.WriterLimitBytes / Megabyte:F0} MB")
            : "–";

        /// <summary>"none", or how many and the stream that dropped most.</summary>
        public static string Drops(double inLastMinute, string most) =>
            inLastMinute > 0 ? FormattableString.Invariant($"{inLastMinute:F0}, most {most}") : "none";

        /// <summary>The managed heap, and how fast it grew; bytesPerMinute is NaN until that is known.</summary>
        public static string Heap(long bytes, double bytesPerMinute)
        {
            string size = Readout.Size(bytes);
            if (double.IsNaN(bytesPerMinute)) return size;
            return FormattableString.Invariant($"{size}, {(bytesPerMinute < 0 ? "−" : "+")}{Math.Abs(bytesPerMinute) / Megabyte:F1} MB/min");
        }

        /// <summary>The free storage, and when it is full at the rate written; freeBytes is -1 when not known.</summary>
        public static string Storage(long freeBytes, double bytesPerSecond)
        {
            if (freeBytes < 0) return "–";
            double left = Readout.SecondsLeft(freeBytes, bytesPerSecond);
            string free = Readout.Size(freeBytes);
            return double.IsInfinity(left) ? free : free + ", full in " + Readout.Span(left);
        }

        /// <summary>The battery's temperature and charge, and whether it is plugged in; what the device did not say is left out.</summary>
        public static string Battery(DeviceStatus? device)
        {
            if (!(device is DeviceStatus d)) return "–";
            string text = float.IsNaN(d.BatteryTemperatureDegC) ? "" : FormattableString.Invariant($"{d.BatteryTemperatureDegC:F0} °C");
            if (!float.IsNaN(d.BatteryPercent)) text += (text.Length > 0 ? ", " : "") + FormattableString.Invariant($"{d.BatteryPercent:F0} %");
            if (d.Plugged > 0) text += (text.Length > 0 ? ", " : "") + "plugged in";
            return text.Length > 0 ? text : "–";
        }
    }
}
