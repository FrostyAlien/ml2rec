using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Xml;
using Unity.XR.CoreUtils.Editor;
using UnityEditor;
using UnityEngine;

namespace Ml2Rec.Editor
{
    /// <summary>
    /// A Project Validation rule for Android: the permissions the project's recording config assets need that the app's
    /// main manifest does not declare. ml2rec adds nothing to the manifest: the app adds them, on the Magic Leap SDK's
    /// Project Settings &gt; Magic Leap &gt; Permissions page. A config built in code is covered at start: its streams are
    /// skipped, each named.
    /// </summary>
    static class PermissionValidation
    {
        internal const string ManifestPath = "Assets/Plugins/Android/AndroidManifest.xml";
        const string Android = "http://schemas.android.com/apk/res/android";

        [InitializeOnLoadMethod]
        static void AddRule()
        {
            const string ok = "The app's manifest declares every permission its recording config assets need.";
            var rule = new BuildValidationRule { Category = "ml2rec", Message = ok, Error = false };
            rule.CheckPredicate = () =>
            {
                var missing = Missing(Declared(), ConfigAssets());
                rule.Message = missing.Count == 0 ? ok : Describe(missing);
                return missing.Count == 0;
            };
            BuildValidator.AddRules(BuildTargetGroup.Android, new[] { rule });
        }

        // What the rule says while permissions are missing: each one, with the config assets that need it.
        internal static string Describe(Dictionary<string, List<string>> missing) =>
            "The app's manifest does not declare " +
            string.Join("; ", missing.Select(m => $"{m.Key} (for {string.Join(", ", m.Value)})")) +
            ". Their streams are skipped at start: add them in Project Settings > Magic Leap > Permissions.";

        // Each permission that the configs need and the declared set lacks, with the configs that need it.
        internal static Dictionary<string, List<string>> Missing(ICollection<string> declared,
            IEnumerable<(string Name, RecordingConfig Config)> configs)
        {
            var missing = new Dictionary<string, List<string>>();
            foreach (var (name, config) in configs)
            {
                ResolvedConfig resolved;
                try
                {
                    resolved = config.Resolve();
                }
                catch (System.Exception)
                {
                    continue;  // its own editor reports a config that does not resolve
                }
                foreach (string p in resolved.Permissions)
                {
                    if (declared.Contains(p)) continue;
                    if (!missing.TryGetValue(p, out var names)) missing[p] = names = new List<string>();
                    if (!names.Contains(name)) names.Add(name);
                }
            }
            return missing;
        }

        // The permissions the main manifest declares; none while Unity builds its own.
        internal static HashSet<string> Declared(string path = ManifestPath)
        {
            var declared = new HashSet<string>();
            if (!UsesCustomManifest() || !File.Exists(path)) return declared;
            var doc = new XmlDocument();
            doc.Load(path);
            foreach (XmlNode node in doc.DocumentElement.SelectNodes("uses-permission"))
                declared.Add(((XmlElement)node).GetAttribute("name", Android));
            return declared;
        }

        static IEnumerable<(string, RecordingConfig)> ConfigAssets()
        {
            foreach (string guid in AssetDatabase.FindAssets("t:" + nameof(RecordingConfigAsset)))
            {
                string path = AssetDatabase.GUIDToAssetPath(guid);
                var asset = AssetDatabase.LoadAssetAtPath<RecordingConfigAsset>(path);
                if (asset == null) continue;
                RecordingConfig config;
                try
                {
                    config = asset.ToConfig();
                }
                catch (System.Exception)
                {
                    continue;
                }
                yield return (path, config);
            }
        }

        // Whether the build uses the main manifest at ManifestPath (Custom Main Manifest).
        static bool UsesCustomManifest() =>
            new SerializedObject(AssetDatabase.LoadAllAssetsAtPath("ProjectSettings/ProjectSettings.asset")[0])
                .FindProperty("useCustomMainManifest")?.boolValue ?? File.Exists(ManifestPath);

    }
}
