using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using Newtonsoft.Json.Linq;

namespace Ml2Rec
{
    /// <summary>Why a configuration cannot be recorded, one line per mistake.</summary>
    public sealed class ConfigException : Exception
    {
        /// <summary>Each mistake, starting with the path of its key, such as "streams.head_pose.rate_hz".</summary>
        public IReadOnlyList<string> Errors { get; }

        public ConfigException(IReadOnlyList<string> errors) : base(string.Join("\n", errors)) => Errors = errors;
    }

    // What a configuration records: the streams asked for and what they need. The same function exists in
    // Python (resolver.py). Both run the cases of registry/resolver_cases.json; a change here is a change there.
    static class Resolver
    {
        public const int Version = 1;

        public static JObject Resolve(JObject config, JObject registry, JObject presets)
        {
            var errors = new List<string>();
            config = WithPreset(config, presets, errors);
            Check(config, registry, errors, out JObject given, out HashSet<string> off, out JObject session, out List<string> wanted);
            if (errors.Count > 0) throw new ConfigException(errors);

            var entries = (JObject)registry["streams"];
            var outputs = (JObject)registry["outputs"];
            var reasons = new Dictionary<string, string>();

            bool Add(string name, string reason)
            {
                if (given.ContainsKey(name)) return false;
                if (off.Contains(name))
                {
                    errors.Add($"{reason}: needs {name}, which is switched off");
                    return false;
                }
                if ((bool?)entries[name]["sensitive"] == true)
                {
                    errors.Add($"{reason}: needs {name}, which is never switched on by itself: add it");
                    return false;
                }
                given[name] = new JObject();
                reasons[name] = reason;
                return true;
            }

            foreach (string output in wanted)
                foreach (string name in Names(outputs[output]["needs"]))
                    Add(name, "outputs." + output);
            foreach (JProperty entry in entries.Properties())
                if ((bool?)entry.Value["always"] == true) Add(entry.Name, "in every recording");
            var pending = new Queue<string>(entries.Properties().Select(p => p.Name).Where(given.ContainsKey));
            while (pending.Count > 0)
            {
                string name = pending.Dequeue();
                foreach (string needed in Names(entries[name]["needs_streams"]))
                    if (Add(needed, "streams." + name)) pending.Enqueue(needed);
            }
            var streams = new JObject();
            foreach (JProperty entry in entries.Properties())
            {
                if (!(given[entry.Name] is JObject options)) continue;
                var part = new JObject();
                if (entry.Value["options"] is JObject known)
                    foreach (JProperty o in known.Properties()) part[o.Name] = (options[o.Name] ?? o.Value["default"]).DeepClone();
                streams[entry.Name] = part;
            }
            CheckConflicts(streams, session, registry, errors);
            if (errors.Count > 0) throw new ConfigException(errors);

            var supported = new JArray();
            var unsupported = new JObject();
            var warnings = new JArray();
            foreach (JProperty output in outputs.Properties())
            {
                string[] missing = Missing(output.Value["needs"], streams);
                if (missing.Length > 0)
                {
                    unsupported[output.Name] = new JArray(missing.Cast<object>().ToArray());
                    continue;
                }
                supported.Add(output.Name);
                string[] better = Missing(output.Value["improved_by"], streams);
                if (wanted.Contains(output.Name) && better.Length > 0)
                    warnings.Add($"outputs.{output.Name}: better with {string.Join(", ", better)}");
            }
            var resolved = new JObject { ["version"] = Version };
            if (config["preset"] != null) resolved["preset"] = config["preset"].DeepClone();
            foreach (JProperty p in session.Properties()) resolved[p.Name] = p.Value.DeepClone();
            resolved["streams"] = streams;
            resolved["added"] = new JArray(streams.Properties().Where(s => reasons.ContainsKey(s.Name))
                .Select(s => new JObject { ["stream"] = s.Name, ["reason"] = reasons[s.Name] }).Cast<object>().ToArray());
            resolved["outputs"] = new JObject
            {
                ["wanted"] = new JArray(wanted.Cast<object>().ToArray()),
                ["supported"] = supported,
                ["unsupported"] = unsupported,
            };
            resolved["warnings"] = warnings;
            return resolved;
        }

        static IEnumerable<string> Names(JToken list) => list == null ? Enumerable.Empty<string>() : list.Values<string>();

        static string[] Missing(JToken names, JObject streams) => Names(names).Where(n => !streams.ContainsKey(n)).ToArray();

        // The preset's values, replaced by the configuration's own.
        static JObject WithPreset(JObject config, JObject presets, List<string> errors)
        {
            JToken name = config["preset"];
            if (name == null) return config;
            if (name.Type != JTokenType.String)
            {
                errors.Add("preset: must be a string");
                return config;
            }
            if (!(presets[(string)name] is JObject preset))
            {
                errors.Add($"preset: no preset {name}");
                return config;
            }
            var merged = new JObject();
            foreach (JProperty p in preset.Properties())
                if (p.Name != "streams" && p.Name != "measured") merged[p.Name] = p.Value.DeepClone();
            foreach (JProperty p in config.Properties())
                if (p.Name != "streams") merged[p.Name] = p.Value.DeepClone();
            var streams = (JObject)preset["streams"].DeepClone();
            merged["streams"] = streams;
            JToken own = config["streams"];
            if (own == null) return merged;
            if (!(own is JObject ownStreams))
            {
                merged["streams"] = own.DeepClone();
                return merged;
            }
            foreach (JProperty s in ownStreams.Properties())
            {
                if (s.Value is JObject options && streams[s.Name] is JObject old)
                    foreach (JProperty o in options.Properties()) old[o.Name] = o.Value.DeepClone();
                else
                    streams[s.Name] = s.Value.DeepClone();
            }
            return merged;
        }

        // The enabled streams with the options given, the streams switched off, the session options, and the wanted outputs.
        static void Check(JObject config, JObject registry, List<string> errors, out JObject streams, out HashSet<string> off, out JObject session,
            out List<string> wanted)
        {
            var entries = (JObject)registry["streams"];
            var sessionOptions = (JObject)registry["session"];
            foreach (JProperty p in config.Properties())
            {
                if (p.Name == "app_streams")
                    errors.Add("app_streams: declare app streams in code, with RecordingConfig.RegisterStream<T>");
                else if (p.Name != "version" && p.Name != "preset" && p.Name != "streams" && p.Name != "outputs" && !sessionOptions.ContainsKey(p.Name))
                    errors.Add(p.Name + ": unknown");
            }
            // Compared as tokens: a number beyond 64 bits is a BigInteger, which (long) would throw on.
            if (!JToken.DeepEquals(config["version"], Version)) errors.Add($"version: must be {Version}");
            session = new JObject();
            foreach (JProperty o in sessionOptions.Properties())
            {
                JToken value = config[o.Name] ?? o.Value["default"];
                session[o.Name] = value.DeepClone();
                string problem = Problem(value, o.Value);
                if (problem != null) errors.Add($"{o.Name}: {problem}");
            }
            streams = new JObject();
            off = new HashSet<string>();
            if (!(config["streams"] is JObject given))
            {
                errors.Add("streams: must be an object");
                given = new JObject();
            }
            foreach (JProperty s in given.Properties())
            {
                if (!(entries[s.Name] is JObject entry))
                {
                    errors.Add($"streams.{s.Name}: no such stream");
                    continue;
                }
                if (!(s.Value is JObject options))
                {
                    errors.Add($"streams.{s.Name}: must be an object");
                    continue;
                }
                var part = new JObject();
                bool enabled = true;
                foreach (JProperty o in options.Properties())
                {
                    string path = $"streams.{s.Name}.{o.Name}";
                    if (o.Name == "enabled")
                    {
                        if (o.Value.Type != JTokenType.Boolean) errors.Add(path + ": must be true or false");
                        else if (!(enabled = (bool)o.Value) && (bool?)entry["always"] == true) errors.Add($"{path}: {s.Name} is in every recording");
                        continue;
                    }
                    JToken option = entry["options"]?[o.Name];
                    string problem = option == null ? "unknown" : Problem(o.Value, option);
                    if (problem != null) errors.Add($"{path}: {problem}");
                    part[o.Name] = o.Value.DeepClone();
                }
                if (enabled) streams[s.Name] = part;
                else off.Add(s.Name);
            }
            wanted = new List<string>();
            JToken outputs = config["outputs"];
            if (outputs == null) return;
            var list = outputs as JArray ?? new JArray();
            if (!(outputs is JArray) || list.Any(o => o.Type != JTokenType.String)) errors.Add("outputs: must be a list of strings");
            foreach (JToken o in list)
            {
                if (o.Type != JTokenType.String) continue;
                if (registry["outputs"][(string)o] == null) errors.Add("outputs: no output " + o);
                else wanted.Add((string)o);
            }
        }

        static string Problem(JToken value, JToken option)
        {
            string type = (string)option["type"];
            if (type == "boolean") return value.Type == JTokenType.Boolean ? null : "must be true or false";
            if (type == "choice")
            {
                bool ok = value.Type == JTokenType.String && Names(option["choices"]).Contains((string)value);
                return ok ? null : "must be one of " + string.Join(", ", Names(option["choices"]));
            }
            bool integer = type == "integer";
            if (value.Type == JTokenType.Integer || (value.Type == JTokenType.Float && !integer))
            {
                double v = (double)value;
                if (v >= (double)option["min"] && v <= (double)option["max"]) return null;
            }
            return string.Format(CultureInfo.InvariantCulture, "must be {0} from {1} to {2}", integer ? "an integer" : "a number", option["min"], option["max"]);
        }

        static void CheckConflicts(JObject streams, JObject session, JObject registry, List<string> errors)
        {
            var entries = (JObject)registry["streams"];
            if (registry["max_encoder_sessions"] is JToken limitToken)
            {
                int limit = (int)limitToken;
                int sessions = streams.Properties().Sum(s => (int?)entries[s.Name]["encoder_sessions"] ?? 0);
                if (sessions > limit) errors.Add($"streams: needs {sessions} encoder sessions, limit is {limit}");
            }
            foreach (JProperty s in streams.Properties())
            {
                if (entries[s.Name]["needs_session"] is JObject needs)
                    foreach (JProperty n in needs.Properties())
                        if (!Same(session[n.Name], n.Value)) errors.Add($"streams.{s.Name}: needs {n.Name} to be {n.Value}");
                if (entries[s.Name]["same_options"] is JObject same)
                    foreach (JProperty other in same.Properties())
                        foreach (string key in Names(other.Value))
                            if (streams[other.Name] != null && !Same(s.Value[key], streams[other.Name][key]))
                                errors.Add($"streams.{s.Name}.{key}: must equal streams.{other.Name}.{key}");
                if (!(entries[s.Name]["option_needs"] is JObject optionNeeds)) continue;
                foreach (JProperty option in optionNeeds.Properties())
                {
                    if (Same(s.Value[option.Name], entries[s.Name]["options"][option.Name]["default"])) continue;
                    string path = $"streams.{s.Name}.{option.Name}";
                    if (option.Value["session"] is JObject sessionNeeds)
                        foreach (JProperty n in sessionNeeds.Properties())
                            if (!Same(session[n.Name], n.Value)) errors.Add($"{path}: needs {n.Name} to be {n.Value}");
                    if (option.Value["not_with"] is JObject notWith)
                        foreach (JProperty other in notWith.Properties())
                            if (streams[other.Name] != null) errors.Add($"{path}: not while {other.Name} is recorded: {other.Value}");
                }
            }
        }

        // Equal as Python's == finds two JSON values: 15 equals 15.0, and objects match in any order.
        static bool Same(JToken a, JToken b)
        {
            if (a == null || b == null) return a == b;
            if (IsNumber(a) && IsNumber(b) && a.Type != b.Type) return (double)a == (double)b;
            if (a is JArray x && b is JArray y) return x.Count == y.Count && x.Zip(y, Same).All(same => same);
            if (a is JObject p && b is JObject q)
                return p.Count == q.Count && p.Properties().All(r => q.TryGetValue(r.Name, out JToken v) && Same(r.Value, v));
            return JToken.DeepEquals(a, b);
        }

        // Python's bool is an int: True == 1.
        static bool IsNumber(JToken t) => t.Type == JTokenType.Integer || t.Type == JTokenType.Float || t.Type == JTokenType.Boolean;
    }
}
