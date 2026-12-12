using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace Ml2Rec
{
    /// <summary>Whether the people recorded agreed. Every recording says so.</summary>
    public enum Consent
    {
        /// <summary>The people recorded agreed, under the protocol given with it.</summary>
        Obtained,
        /// <summary>For example a test without participants.</summary>
        NotRequired,
    }

    // A recording's folder: its files, recording.vrs and, after a sleep, recording_2.vrs and so on; and session.json,
    // which tells what they are without opening them.
    sealed class SessionFolder
    {
        public const string Recording = "recording.vrs";
        const string Sidecar = "session.json";

        public string Path { get; }
        readonly JObject info;
        JObject current;  // the file being recorded

        SessionFolder(string path, JObject info)
        {
            Path = path;
            this.info = info;
        }

        /// <summary>UTC time, app and label, in letters, digits, '-' and '_'.</summary>
        public static string Name(DateTime utc, string app, string label)
        {
            string name = utc.ToString("yyyyMMdd'T'HHmmss'Z'", CultureInfo.InvariantCulture) + "_" + Safe(app);
            return string.IsNullOrEmpty(label) ? name : name + "_" + Safe(label);
        }

        /// <summary>The name of the folder's nth file, from 1.</summary>
        public static string FileName(int n) => n == 1 ? Recording : "recording_" + n.ToString(CultureInfo.InvariantCulture) + ".vrs";

        static string Safe(string s)
        {
            var sb = new StringBuilder(s.Length);
            foreach (char c in s) sb.Append((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ? c : '_');
            return sb.ToString();
        }

        static readonly object CreateLock = new object();

        /// <summary>A new folder under root, with a number after its name if one of that name is there.</summary>
        public static SessionFolder Create(string root, DateTime utc, string app, string label, JObject info)
        {
            string baseName = System.IO.Path.Combine(root, Name(utc, app, label));
            lock (CreateLock)
            {
                for (int i = 1; ; ++i)
                {
                    string path = i == 1 ? baseName : baseName + "_" + i.ToString(CultureInfo.InvariantCulture);
                    if (Directory.Exists(path)) continue;
                    Directory.CreateDirectory(path);
                    // Claim session.json exclusively so another process racing on the same UTC second cannot share the folder.
                    string sidecar = System.IO.Path.Combine(path, Sidecar);
                    try
                    {
                        using (new FileStream(sidecar, FileMode.CreateNew, FileAccess.Write, FileShare.None)) { }
                    }
                    catch (IOException)
                    {
                        if (File.Exists(sidecar)) continue;
                        throw;
                    }
                    info["version"] = 2;
                    info["label"] = label ?? "";
                    info["started_utc"] = utc.ToString("o", CultureInfo.InvariantCulture);
                    info["recordings"] = new JArray();
                    var folder = new SessionFolder(path, info);
                    folder.Begin(Recording, null);
                    return folder;
                }
            }
        }

        /// <summary>The name of the file being recorded.</summary>
        public string Current => (string)current["file"];

        /// <summary>A file starts; `continues` is the one it goes on from, after a sleep.</summary>
        public void Begin(string file, string continues)
        {
            current = new JObject { ["file"] = file, ["started_utc"] = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture) };
            if (continues != null) current["continues"] = continues;
            ((JArray)info["recordings"]).Add(current);
            Write("recording");
        }

        /// <summary>
        /// The state of the file being recorded, which the session's status repeats: "recording", "closing" (stopped,
        /// the file not closed yet), "complete", "ended_by_sleep", "ended_by_fault" or "failed". One left at
        /// "recording" was cut off. `asleepS`: after a
        /// sleep, how long it lasted. `fault`: what ended it, such as "storage_low".
        /// </summary>
        public void Write(string status, JArray streams = null, double? asleepS = null, string fault = null)
        {
            current["status"] = status;
            info["status"] = status;
            if (status != "recording") current["stopped_utc"] = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
            if (asleepS.HasValue) current["asleep_s"] = Math.Round(asleepS.Value, 3);
            if (fault != null) current["fault"] = fault;
            if (streams != null) current["streams"] = streams;
            current["parts"] = Files(Current + "*");
            info["files"] = Files("recording*.vrs*");
            // Replaced whole: a crash leaves the old one or the new one.
            string file = System.IO.Path.Combine(Path, Sidecar), next = file + ".new";
            File.WriteAllText(next, info.ToString(Formatting.Indented));
            if (File.Exists(file)) File.Replace(next, file, null);
            else File.Move(next, file);
        }

        JArray Files(string pattern)
        {
            var names = new List<string>();
            foreach (string f in Directory.GetFiles(Path, pattern)) names.Add(System.IO.Path.GetFileName(f));
            names.Sort(StringComparer.Ordinal);
            return new JArray(names);
        }

        public void Delete() => Directory.Delete(Path, true);
    }
}
