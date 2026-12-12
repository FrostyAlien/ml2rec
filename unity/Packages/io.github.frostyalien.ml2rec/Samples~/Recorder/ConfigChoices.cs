using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;

namespace Ml2Rec.Samples
{
    /// <summary>The configurations to choose from: the registry's presets, then the app's own assets.</summary>
    public sealed class ConfigChoices
    {
        readonly List<string> names = new List<string>();
        // Null for a preset.
        readonly List<RecordingConfigAsset> assets = new List<RecordingConfigAsset>();

        public ConfigChoices(IEnumerable<string> presets, IEnumerable<RecordingConfigAsset> configs)
        {
            foreach (string preset in presets)
            {
                names.Add(preset);
                assets.Add(null);
            }
            foreach (RecordingConfigAsset config in configs)
            {
                if (config == null) continue;
                names.Add(config.name);
                assets.Add(config);
            }
        }

        public int Count => names.Count;

        public string Name(int choice) => names[choice];

        /// <summary>The choice with this name, or -1.</summary>
        public int IndexOf(string name) => names.IndexOf(name);

        public RecordingConfig Config(int choice) => assets[choice] != null ? assets[choice].ToConfig() : RecordingConfig.FromPreset(names[choice]);

        /// <summary>
        /// What a configuration records, in a few words: "Video with and without the app, eyes, head, IMU". Streams in
        /// every recording are left out, and so are the clock pairs.
        /// </summary>
        public static string Summary(ResolvedConfig config)
        {
            var streams = new HashSet<string>(config.Streams);
            var parts = new List<string>();
            bool withApp = streams.Contains(Streams.RgbMr), withoutApp = streams.Contains(Streams.RgbCv);
            if (withApp && withoutApp) parts.Add("video with and without the app");
            else if (withApp) parts.Add("video with the app");
            else if (withoutApp) parts.Add("video without the app");
            if (streams.Contains(Streams.EyeGaze) || streams.Contains(Streams.GazeBehavior)) parts.Add("eyes");
            if (streams.Contains(Streams.HeadPose))
            {
                // A rate the configuration asks for is worth saying; the default, which Json fills in, is not.
                JToken rate = JObject.Parse(config.RequestedJson)["streams"]?[Streams.HeadPose]?["rate_hz"];
                parts.Add(rate != null ? FormattableString.Invariant($"head at {(double)rate:0.#} Hz") : "head");
            }
            bool imu = false;
            foreach (string stream in Streams.Imu) imu |= streams.Contains(stream);
            if (imu) parts.Add("IMU");
            if (streams.Contains(Streams.RenderedPose)) parts.Add("rendered views");
            if (parts.Count == 0) return "Only what every recording has";
            string summary = string.Join(", ", parts);
            return char.ToUpperInvariant(summary[0]) + summary.Substring(1);
        }

        /// <summary>The data rate the registry estimates: "2.5 MB/s".</summary>
        public static string Rate(ResolvedConfig config) => Readout.Rate(config.BytesPerSecond);

        /// <summary>
        /// What the rate comes to, the free storage and how long it lasts (room, from Room, or null), and the permissions
        /// asked for: "about 8.9 GB an hour; 52.0 GB free, 5 h 54 min at this rate. Asks for the camera."
        /// </summary>
        public static string Facts(ResolvedConfig config, string room = null)
        {
            string facts = Readout.PerHour(config.BytesPerSecond) + (room != null ? "; " + room + "." : ".");
            if (config.Permissions.Length == 0) return facts;
            var asked = new string[config.Permissions.Length];
            for (int i = 0; i < asked.Length; ++i) asked[i] = PermissionName(config.Permissions[i]);
            return facts + " Asks for " + Readout.List(asked) + ".";
        }

        /// <summary>
        /// The free storage and how long it lasts at a rate: "52.0 GB free, 5 h 54 min at this rate"; null when the free
        /// storage is not known. low says whether it is below the marks from which a recording has a storage problem.
        /// </summary>
        public static string Room(long freeBytes, double bytesPerSecond, out bool low)
        {
            low = false;
            if (freeBytes < 0) return null;
            double seconds = Readout.SecondsLeft(freeBytes, bytesPerSecond);
            low = freeBytes < Problems.LowStorageBytes || seconds < Problems.LowStorageSeconds;
            string free = Readout.Size(freeBytes) + " free";
            return double.IsInfinity(seconds) ? free : free + ", " + Readout.Span(seconds) + " at this rate";
        }

        /// <summary>
        /// Why a configuration records a stream, from what the resolver added: "asked for", "in every recording", or "added
        /// for head_pose", another stream or an output that needs it.
        /// </summary>
        public static string Why(ResolvedConfig config, string stream)
        {
            if (!config.Added.TryGetValue(stream, out string reason)) return "asked for";
            int dot = reason.IndexOf('.');
            // The resolver gives "streams.<name>" or "outputs.<name>" for what needs it.
            return dot > 0 ? "added for " + reason.Substring(dot + 1) : reason;
        }

        /// <summary>A permission's name for people.</summary>
        public static string PermissionName(string permission)
        {
            switch (permission)
            {
                case Permissions.Camera: return "the camera";
                case Permissions.EyeTracking: return "eye tracking";
                case Permissions.PupilSize: return "pupil size";
                default: return permission;
            }
        }
    }
}
