using System;
using System.Collections.Generic;
using System.Linq;
using Newtonsoft.Json.Linq;

namespace Ml2Rec
{
    /// <summary>
    /// Which streams a recording skips for the permissions it lacks, and which outputs it can still support. A stream
    /// whose permission is missing keeps its place in the file, empty, and the recording goes on without it; nothing is
    /// ever switched on. No stream that another needs_streams needs a permission (the registry's tests hold it). Python's ml2rec.availability does the
    /// same, against the same cases (registry/availability_cases.json).
    /// </summary>
    static class Availability
    {
        // Each permission the streams need and the app lacks, with the streams that need it, in the order of the
        // streams. Missing: not declared in the manifest, or dangerous and not granted; a normal one is granted at install.
        public static List<(string Permission, List<string> Streams)> Missing(IEnumerable<string> streams,
            Func<string, bool> declared, Func<string, bool> granted)
        {
            var levels = Registry.Document["permission_levels"] as JObject;
            var out_ = new List<(string, List<string>)>();
            foreach (string stream in streams)
            {
                foreach (string p in Registry.Document["streams"][stream]?["permissions"]?.Values<string>() ?? Enumerable.Empty<string>())
                {
                    bool dangerous = (string)levels?[p] != "normal";
                    if (declared(p) && (!dangerous || granted(p))) continue;
                    int i = out_.FindIndex(m => m.Item1 == p);
                    if (i < 0) out_.Add((p, new List<string> { stream }));
                    else out_[i].Item2.Add(stream);
                }
            }
            return out_;
        }

        // What a start skips for the permissions it lacks: each stream that needs a missing one, with the first it lacks.
        public static Dictionary<string, (string Reason, string Detail)> Skips(IEnumerable<string> streams,
            Func<string, bool> declared, Func<string, bool> granted)
        {
            var skips = new Dictionary<string, (string, string)>();
            foreach (var (permission, needers) in Missing(streams, declared, granted))
                foreach (string s in needers)
                    if (!skips.ContainsKey(s)) skips[s] = ("permission_missing", permission);
            return skips;
        }

        // What a recording of these streams that skips these leaves: every skipped stream and the outputs it supports. Python's ml2rec.availability.availability gives the same.
        public static JObject Of(IReadOnlyList<string> streams, IReadOnlyDictionary<string, (string Reason, string Detail)> skips)
        {
            var skipped = new Dictionary<string, (string Reason, string Detail)>();  // in the order of the streams
            foreach (string s in streams)
                if (skips.TryGetValue(s, out var why)) skipped[s] = why;
            var supported = new JArray();
            var unsupported = new JObject();
            foreach (var output in (JObject)Registry.Document["outputs"])
            {
                var why = output.Value["needs"].Values<string>()
                    .Where(n => skipped.ContainsKey(n) || !streams.Contains(n))
                    .Select(n => skipped.ContainsKey(n) ? n + " skipped" : n + " not recorded")
                    .ToArray();
                if (why.Length > 0) unsupported[output.Key] = string.Join(", ", why);
                else supported.Add(output.Key);
            }
            var skippedJson = new JObject();
            foreach (string s in streams)
                if (skipped.TryGetValue(s, out var why))
                    skippedJson[s] = new JObject { ["reason"] = why.Reason, ["detail"] = why.Detail };
            return new JObject
            {
                ["skipped"] = skippedJson,
                ["outputs"] = new JObject { ["supported"] = supported, ["unsupported"] = unsupported },
            };
        }
    }
}
