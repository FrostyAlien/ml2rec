using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Ml2Rec
{
    /// <summary>The streams' names, for RecordingConfig.</summary>
    public static class Streams
    {
        public const string RgbCv = "rgb_cv";
        public const string RgbMr = "rgb_mr";
        public const string EyeGaze = "eye_gaze";
        public const string GazeBehavior = "gaze_behavior";
        public const string HeadPose = "head_pose";
        public const string RenderedPose = "rendered_pose";
        public const string ImuLeftAccelerometer = "imu_left_accelerometer";
        public const string ImuLeftGyroscope = "imu_left_gyroscope";
        public const string ImuRightAccelerometer = "imu_right_accelerometer";
        public const string ImuRightGyroscope = "imu_right_gyroscope";

        /// <summary>The headset's accelerometers and gyroscopes.</summary>
        public static readonly IReadOnlyList<string> Imu = new[] { ImuLeftAccelerometer, ImuLeftGyroscope, ImuRightAccelerometer, ImuRightGyroscope };
    }

    /// <summary>
    /// What to record: a preset, or streams one by one, or both. Built in code or read from JSON; every way
    /// gives the same document. registry/registry.json has every stream and its options.
    /// </summary>
    public sealed class RecordingConfig
    {
        readonly JObject json;

        /// <summary>No preset and no streams: only those in every recording, until some are enabled.</summary>
        public RecordingConfig() : this(new JObject { ["version"] = Resolver.Version, ["streams"] = new JObject() }) { }

        RecordingConfig(JObject json) => this.json = json;

        /// <summary>The preset's streams, which the other methods change.</summary>
        public static RecordingConfig FromPreset(string preset)
        {
            var config = new RecordingConfig();
            config.json["preset"] = preset;
            return config;
        }

        /// <summary>
        /// Throws if it is not a JSON object, and a ConfigException if a key is given twice. What it says is
        /// checked by Resolve.
        /// </summary>
        public static RecordingConfig FromJson(string json) => new RecordingConfig(Registry.Parse(json));

        /// <summary>The presets' names.</summary>
        public static IEnumerable<string> Presets => Registry.Presets.Properties().Select(p => p.Name);

        /// <summary>Records a stream, with its options at their defaults unless Set changes them.</summary>
        public RecordingConfig Enable(string stream) => SetValue(stream, "enabled", true);

        /// <summary>Like Enable, for each stream, such as Streams.Imu.</summary>
        public RecordingConfig Enable(IEnumerable<string> streams)
        {
            foreach (string s in streams) Enable(s);
            return this;
        }

        /// <summary>
        /// Switches a stream off, also one the preset records. One that another stream or a wanted output
        /// needs then makes Resolve fail; it is never switched back on.
        /// </summary>
        public RecordingConfig Disable(string stream) => SetValue(stream, "enabled", false);

        /// <summary>Like Disable, for each stream.</summary>
        public RecordingConfig Disable(IEnumerable<string> streams)
        {
            foreach (string s in streams) Disable(s);
            return this;
        }

        /// <summary>An option of a stream, which it also enables unless it is disabled.</summary>
        public RecordingConfig Set(string stream, string option, double value) => SetValue(stream, option, value);

        /// <summary>Like Set, for an integer option.</summary>
        public RecordingConfig Set(string stream, string option, long value) => SetValue(stream, option, value);

        /// <summary>Like Set, for a choice.</summary>
        public RecordingConfig Set(string stream, string option, string value) => SetValue(stream, option, value);

        RecordingConfig SetValue(string stream, string option, JToken value)
        {
            if (!(json["streams"] is JObject streams)) json["streams"] = streams = new JObject();
            if (!(streams[stream] is JObject options)) streams[stream] = options = new JObject();
            options[option] = value;
            return this;
        }

        /// <summary>Says that this output is wanted: what it needs is then added, or refused with the reason.</summary>
        public RecordingConfig Want(string output)
        {
            if (!(json["outputs"] is JArray outputs)) json["outputs"] = outputs = new JArray();
            outputs.Add(output);
            return this;
        }

        /// <summary>That the app opens the main RGB camera itself. Mixed reality video is then refused.</summary>
        public RecordingConfig AppOwnsMainCamera()
        {
            json["main_camera_owner"] = "app";
            return this;
        }

        /// <summary>
        /// Whether a recording that a sleep of the headset ended goes on, once the headset wakes, in the next file of its
        /// folder: recording_2.vrs, then recording_3.vrs and so on. Off by default: the recording ends. Not tested on the
        /// headset yet: no real suspend has been recorded with it.
        /// </summary>
        public RecordingConfig ResumeAfterSleep(bool on = true)
        {
            json["resume_after_sleep"] = on;
            return this;
        }

        /// <summary>The configuration document, as FromJson reads it.</summary>
        public string ToJson() => json.ToString(Formatting.None);

        /// <summary>The streams to record, or a ConfigException with every mistake.</summary>
        public ResolvedConfig Resolve() => new ResolvedConfig(ToJson(), Resolver.Resolve(json, Registry.Document, Registry.Presets));
    }

    /// <summary>A configuration that can be recorded: what Recorder.Configure takes.</summary>
    public sealed partial class ResolvedConfig
    {
        /// <summary>The configuration it was made from.</summary>
        public string RequestedJson { get; }
        /// <summary>What the core gets and the file keeps.</summary>
        public string Json { get; }
        /// <summary>Every stream it records, in the order of the registry.</summary>
        public IReadOnlyList<string> Streams { get; }
        /// <summary>The preset's name, or empty.</summary>
        public string Preset { get; }
        /// <summary>The streams that were not asked for, each with the reason.</summary>
        public IReadOnlyDictionary<string, string> Added { get; }
        /// <summary>The outputs the recording will support.</summary>
        public IReadOnlyList<string> SupportedOutputs { get; }
        /// <summary>The outputs that will not be possible, each with the streams it lacks.</summary>
        public IReadOnlyDictionary<string, string[]> UnsupportedOutputs { get; }
        /// <summary>A wanted output that a stream not recorded would improve.</summary>
        public IReadOnlyList<string> Warnings { get; }
        /// <summary>The Android permissions the streams need.</summary>
        public string[] Permissions { get; }
        /// <summary>
        /// Each permission the streams need that the app does not hold now, with the streams that need it. Start skips
        /// those streams and records the rest; an app that must not record without one checks this first.
        /// </summary>
        public IReadOnlyDictionary<string, string[]> MissingPermissions() =>
            Skips(Streams).GroupBy(s => s.Permission, s => s.Stream).ToDictionary(g => g.Key, g => g.ToArray());

        // Each stream whose permission the app does not hold now, with the first it lacks, in the order of the streams.
        internal static List<(string Stream, string Permission)> Skips(IEnumerable<string> streams)
        {
            var skips = new List<(string, string)>();
            foreach (string stream in streams)
            {
                string missing = PermissionsOf(stream).FirstOrDefault(p => !Ml2Rec.Permissions.IsGranted(p));
                if (missing != null) skips.Add((stream, missing));
            }
            return skips;
        }

        static IEnumerable<string> PermissionsOf(string stream) =>
            Registry.Document["streams"][stream]?["permissions"]?.Values<string>() ?? Enumerable.Empty<string>();

        /// <summary>What the file grows by, as the registry estimates it.</summary>
        public double BytesPerSecond { get; }
        /// <summary>The hardware encoder's sessions it takes.</summary>
        public int EncoderSessions { get; }
        /// <summary>Whether a recording that a sleep ended goes on in the next file of its folder.</summary>
        public bool ResumeAfterSleep { get; }

        internal ResolvedConfig(string requested, JObject json)
        {
            RequestedJson = requested;
            Json = json.ToString(Formatting.None);
            Preset = (string)json["preset"] ?? "";
            Streams = ((JObject)json["streams"]).Properties().Select(p => p.Name).ToArray();
            Added = json["added"].ToDictionary(a => (string)a["stream"], a => (string)a["reason"]);
            SupportedOutputs = json["outputs"]["supported"].Values<string>().ToArray();
            UnsupportedOutputs = ((JObject)json["outputs"]["unsupported"]).Properties().ToDictionary(p => p.Name, p => p.Value.Values<string>().ToArray());
            Warnings = json["warnings"].Values<string>().ToArray();
            ResumeAfterSleep = (bool?)json["resume_after_sleep"] ?? false;
            foreach (JProperty stream in ((JObject)json["streams"]).Properties())
            {
                JToken entry = Registry.Document["streams"][stream.Name];
                EncoderSessions += (int?)entry["encoder_sessions"] ?? 0;
                BytesPerSecond += EstimatedBytesPerSecond(entry, (JObject)stream.Value);
            }
            Permissions = Streams.SelectMany(PermissionsOf).Distinct().ToArray();
        }
    }

    public sealed partial class ResolvedConfig
    {
        static double EstimatedBytesPerSecond(JToken entry, JObject options)
        {
            double rate = entry["rate_option"] != null ? (double)options[(string)entry["rate_option"]] : (double?)entry["rate_hz"] ?? 0;
            if (entry["default_bits_per_pixel"] == null) return rate * ((double?)entry["bytes_per_sample"] ?? 0);
            double bits = (double)options["bitrate_bps"];
            if (bits == 0) bits = (double)options["width"] * (double)options["height"] * rate * (double)entry["default_bits_per_pixel"];
            return bits / 8;
        }
    }

    // The package's copy of registry/registry.json and registry/presets.json.
    static class Registry
    {
        static JObject document, presets;

        public static JObject Document => document ??= Load("registry");
        public static JObject Presets => presets ??= (JObject)Load("presets")["presets"];

        static JObject Load(string name) => Parse(Resources.Load<TextAsset>("ml2rec/" + name).text);

        // Without Newtonsoft's guessing: a string that looks like a date stays a string.
        public static JObject Parse(string json)
        {
            RefuseKeysGivenTwice(json);
            using (var reader = new JsonTextReader(new StringReader(json)) { DateParseHandling = DateParseHandling.None })
                return JObject.Load(reader);
        }

        // Names the first key given twice, in document order, with its path as resolver.py names it.
        static void RefuseKeysGivenTwice(string json)
        {
            var open = new Stack<(HashSet<string> keys, string path)>();
            string key = null;
            using (var reader = new JsonTextReader(new StringReader(json)) { DateParseHandling = DateParseHandling.None })
                while (reader.Read())
                {
                    switch (reader.TokenType)
                    {
                        case JsonToken.StartObject:
                        case JsonToken.StartArray:
                            string path = open.Count == 0 ? "" : open.Peek().keys == null ? open.Peek().path : Join(open.Peek().path, key);
                            open.Push((reader.TokenType == JsonToken.StartObject ? new HashSet<string>() : null, path));
                            break;
                        case JsonToken.EndObject:
                        case JsonToken.EndArray:
                            open.Pop();
                            break;
                        case JsonToken.PropertyName:
                            key = (string)reader.Value;
                            if (!open.Peek().keys.Add(key)) throw new ConfigException(new[] { Join(open.Peek().path, key) + ": given twice" });
                            break;
                    }
                }
        }

        static string Join(string path, string key) => path.Length == 0 ? key : path + "." + key;
    }
}
