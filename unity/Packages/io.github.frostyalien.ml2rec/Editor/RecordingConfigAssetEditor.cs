using System;
using System.Globalization;
using System.Linq;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;
using UnityEditor;
using UnityEngine;

namespace Ml2Rec.Editor
{
    // Every stream of the registry with its options, and, live, what the configuration records and costs.
    [CustomEditor(typeof(RecordingConfigAsset))]
    sealed class RecordingConfigAssetEditor : UnityEditor.Editor
    {
        bool showJson;

        public override void OnInspectorGUI()
        {
            var asset = (RecordingConfigAsset)target;
            JObject json;
            try
            {
                json = Registry.Parse(asset.Json);
            }
            catch (Exception e)
            {
                EditorGUILayout.HelpBox("Not a JSON object: " + e.Message, MessageType.Error);
                DrawDefaultInspector();
                return;
            }
            string unreadable = Unreadable(json);
            if (unreadable != null)
            {
                EditorGUILayout.HelpBox("The fields cannot show this value; fix it in the JSON: " + unreadable, MessageType.Error);
                DrawDefaultInspector();
                return;
            }
            EditorGUI.BeginChangeCheck();
            DrawPreset(json);
            DrawSession(json);
            foreach (JProperty entry in ((JObject)Registry.Document["streams"]).Properties())
                if ((bool?)entry.Value["always"] != true) DrawStream(json, entry);
            DrawOutputs(json);
            if (EditorGUI.EndChangeCheck())
            {
                Undo.RecordObject(asset, "Change recording config");
                asset.Json = json.ToString(Formatting.None);
                EditorUtility.SetDirty(asset);
            }
            EditorGUILayout.Space();
            DrawResolved(asset);
            showJson = EditorGUILayout.Foldout(showJson, "JSON");
            if (showJson) DrawDefaultInspector();
        }

        // The first value of a type the fields cannot show, or null. Ranges and names are the resolver's to check.
        internal static string Unreadable(JObject json)
        {
            if (json["preset"] is JToken preset && preset.Type != JTokenType.String) return "preset: must be a string";
            foreach (JProperty option in ((JObject)Registry.Document["session"]).Properties())
                if (WrongType(json[option.Name], option.Value) is string problem) return $"{option.Name}: {problem}";
            JToken streams = json["streams"];
            if (streams != null && !(streams is JObject)) return "streams: must be an object";
            foreach (JProperty entry in ((JObject)Registry.Document["streams"]).Properties())
            {
                JToken own = streams?[entry.Name];
                if (own == null) continue;
                if (!(own is JObject options)) return $"streams.{entry.Name}: must be an object";
                if (options["enabled"] is JToken enabled && enabled.Type != JTokenType.Boolean) return $"streams.{entry.Name}.enabled: must be true or false";
                if (!(entry.Value["options"] is JObject known)) continue;
                foreach (JProperty o in known.Properties())
                    if (WrongType(options[o.Name], o.Value) is string problem) return $"streams.{entry.Name}.{o.Name}: {problem}";
            }
            JToken outputs = json["outputs"];
            if (outputs != null && !(outputs is JArray list && list.All(o => o.Type == JTokenType.String))) return "outputs: must be a list of strings";
            return null;
        }

        // OptionField casts to bool, string, long or double: an integer beyond 64 bits does not fit.
        internal static string WrongType(JToken value, JToken option)
        {
            if (value == null) return null;
            bool integer = value is JValue v && v.Value is long;
            switch ((string)option["type"])
            {
                case "boolean":
                    return value.Type == JTokenType.Boolean ? null : "must be true or false";
                case "choice":
                    return value.Type == JTokenType.String ? null : "must be a string";
                case "integer":
                    return integer ? null : "must be an integer";
                default:
                    return integer || value.Type == JTokenType.Float ? null : "must be a number";
            }
        }

        static void DrawPreset(JObject json)
        {
            string[] names = new[] { "(none)" }.Concat(RecordingConfig.Presets).ToArray();
            int index = Math.Max(0, Array.IndexOf(names, (string)json["preset"]));
            int chosen = EditorGUILayout.Popup("Preset", index, names);
            if (chosen == 0) json.Remove("preset");
            else json["preset"] = names[chosen];
        }

        static void DrawSession(JObject json)
        {
            foreach (JProperty option in ((JObject)Registry.Document["session"]).Properties())
            {
                JToken value = SessionValue(json, option.Name);
                JToken chosen = OptionField(ObjectNames.NicifyVariableName(option.Name), option.Value, value);
                if (!JToken.DeepEquals(chosen, value)) json[option.Name] = chosen;
            }
        }

        static void DrawStream(JObject json, JProperty entry)
        {
            bool enabled = IsEnabled(json, entry.Name);
            bool now = EditorGUILayout.ToggleLeft(entry.Name, enabled, EditorStyles.boldLabel);
            if (now != enabled) SetEnabled(json, entry.Name, now);
            if (!now || !(entry.Value["options"] is JObject options)) return;
            EditorGUI.indentLevel++;
            foreach (JProperty option in options.Properties())
            {
                JToken value = OptionValue(json, entry.Name, option.Name);
                JToken chosen = OptionField(option.Name, option.Value, value);
                if (!JToken.DeepEquals(chosen, value)) SetOption(json, entry.Name, option.Name, chosen);
            }
            EditorGUI.indentLevel--;
        }

        // The document as the Inspector reads and changes it: a value is the asset's own, else the preset's, else
        // the registry's default.
        static JObject Streams(JObject json) => json["streams"] as JObject ?? (JObject)(json["streams"] = new JObject());

        static JObject Preset(JObject json) => Registry.Presets[(string)json["preset"] ?? ""] as JObject;

        static JObject PresetStreams(JObject json) => Preset(json)?["streams"] as JObject ?? new JObject();

        internal static JToken SessionValue(JObject json, string option) =>
            json[option] ?? Preset(json)?[option] ?? Registry.Document["session"][option]["default"];

        internal static bool IsEnabled(JObject json, string stream)
        {
            var own = Streams(json)[stream] as JObject;
            return own != null ? (bool?)own["enabled"] ?? true : PresetStreams(json)[stream] != null;
        }

        internal static void SetEnabled(JObject json, string stream, bool on)
        {
            JObject streams = Streams(json);
            bool inPreset = PresetStreams(json)[stream] != null;
            if (!on)
            {
                // Not just without "enabled": an entry with options is recorded.
                if (inPreset) streams[stream] = new JObject { ["enabled"] = false };
                else streams.Remove(stream);
                return;
            }
            if (!(streams[stream] is JObject own)) streams[stream] = own = new JObject();
            if (inPreset) own.Remove("enabled");
            else own["enabled"] = true;
            if (!own.HasValues) streams.Remove(stream);
        }

        internal static JToken OptionValue(JObject json, string stream, string option) =>
            (Streams(json)[stream] as JObject)?[option] ?? PresetStreams(json)[stream]?[option] ?? Registry.Document["streams"][stream]["options"][option]["default"];

        internal static void SetOption(JObject json, string stream, string option, JToken value)
        {
            JObject streams = Streams(json);
            if (!(streams[stream] is JObject own)) streams[stream] = own = new JObject();
            own[option] = value;
        }

        static JToken OptionField(string label, JToken option, JToken value)
        {
            switch ((string)option["type"])
            {
                case "boolean":
                    return EditorGUILayout.Toggle(label, (bool)value);
                case "choice":
                    string[] choices = option["choices"].Values<string>().ToArray();
                    return choices[EditorGUILayout.Popup(label, Math.Max(0, Array.IndexOf(choices, (string)value)), choices)];
                case "integer":
                    return Math.Clamp(EditorGUILayout.LongField(label, (long)value), (long)option["min"], (long)option["max"]);
                default:
                    return Math.Clamp(EditorGUILayout.DoubleField(label, (double)value), (double)option["min"], (double)option["max"]);
            }
        }

        static void DrawOutputs(JObject json)
        {
            EditorGUILayout.LabelField("Wanted outputs", EditorStyles.boldLabel);
            var wanted = json["outputs"] as JArray ?? new JArray();
            foreach (JProperty output in ((JObject)Registry.Document["outputs"]).Properties())
            {
                bool was = wanted.Any(o => (string)o == output.Name);
                bool now = EditorGUILayout.ToggleLeft(output.Name, was);
                if (now && !was) wanted.Add(output.Name);
                if (!now && was) wanted.Remove(wanted.First(o => (string)o == output.Name));
            }
            if (wanted.Count > 0) json["outputs"] = wanted;
            else json.Remove("outputs");
        }

        static void DrawResolved(RecordingConfigAsset asset)
        {
            ResolvedConfig resolved;
            try
            {
                resolved = asset.ToConfig().Resolve();
            }
            catch (ConfigException e)
            {
                EditorGUILayout.HelpBox(string.Join("\n", e.Errors), MessageType.Error);
                return;
            }
            EditorGUILayout.LabelField("Records", EditorStyles.boldLabel);
            foreach (string stream in resolved.Streams)
            {
                string why = resolved.Added.TryGetValue(stream, out string reason) ? "added: " + reason : "";
                EditorGUILayout.LabelField(stream, why);
            }
            EditorGUILayout.LabelField("Outputs it supports", string.Join(", ", resolved.SupportedOutputs));
            foreach (var missing in resolved.UnsupportedOutputs)
                EditorGUILayout.LabelField("Not " + missing.Key, "lacks " + string.Join(", ", missing.Value));
            foreach (string warning in resolved.Warnings) EditorGUILayout.HelpBox(warning, MessageType.Warning);
            double mb = resolved.BytesPerSecond / 1e6;
            EditorGUILayout.HelpBox(string.Format(CultureInfo.InvariantCulture,
                "About {0:F1} MB/s, {1:F1} GB/h, {2} hardware encoder sessions. Estimated from the registry, not measured: " +
                "a preset file says what was measured.", mb, mb * 3.6, resolved.EncoderSessions), MessageType.Info);
        }
    }
}
