using System;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// A command sent over adb as string extras of a broadcast: <c>--es ml2rec_cmd start|stop|discard</c>, and for start
    /// <c>--es preset NAME</c> and <c>--es label LABEL</c>, both optional.
    /// </summary>
    public readonly struct AdbCommand
    {
        public const string CommandKey = "ml2rec_cmd";
        public const string PresetKey = "preset";
        public const string LabelKey = "label";

        public enum Kind
        {
            Start,
            Stop,
            Discard,
        }

        public Kind What { get; }
        /// <summary>A preset's or a config asset's name, or null for the one chosen on the panel.</summary>
        public string Preset { get; }
        /// <summary>Ends the recording folder's name, or null for the app's own label.</summary>
        public string Label { get; }

        AdbCommand(Kind what, string preset, string label)
        {
            What = what;
            Preset = preset;
            Label = label;
        }

        /// <summary>
        /// Reads a command from the extras that extra returns, null for one not given. False when there is none, and
        /// also, with the reason in error, when it is not one of the commands.
        /// </summary>
        public static bool TryParse(Func<string, string> extra, out AdbCommand command, out string error)
        {
            command = default;
            error = null;
            string name = extra(CommandKey)?.Trim();
            if (string.IsNullOrEmpty(name)) return false;
            switch (name.ToLowerInvariant())
            {
                case "start":
                    command = new AdbCommand(Kind.Start, Given(extra(PresetKey)), Given(extra(LabelKey)));
                    return true;
                case "stop":
                    command = new AdbCommand(Kind.Stop, null, null);
                    return true;
                case "discard":
                    command = new AdbCommand(Kind.Discard, null, null);
                    return true;
                default:
                    error = $"Unknown {CommandKey} '{name}': use start, stop or discard.";
                    return false;
            }
        }

        static string Given(string value) => string.IsNullOrWhiteSpace(value) ? null : value.Trim();
    }
}
