using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Ml2Rec
{
    /// <summary>
    /// A stream the app writes itself, registered with RecordingConfig.RegisterStream&lt;T&gt; and made by
    /// Recorder.AppStream&lt;T&gt;. Each Write copies the value into the core and returns: it never waits, allocates or
    /// throws, and any thread the app calls managed code from may make it.
    /// </summary>
    public sealed unsafe class AppStream<T> where T : unmanaged
    {
        readonly Recorder recorder;
        readonly int slot;
        readonly uint size;

        internal AppStream(Recorder recorder, string name, int slot, int size)
        {
            this.recorder = recorder;
            Name = name;
            this.slot = slot;
            this.size = (uint)size;
        }

        /// <summary>The stream's name, its label in the file.</summary>
        public string Name { get; }

        /// <summary>
        /// Writes the value, stamped now. Ok once the record is admitted to the file, when the value may be reused.
        /// State while not recording or paused, and between the files of a sleep; NoSpace or IO once storage or a write
        /// ended capture; Full when the stream's queue has no room (the record is counted as dropped).
        /// </summary>
        public Status Write(in T value)
        {
            fixed (T* p = &value) return (Status)recorder.AppWrite(slot, 0, p, size);
        }

        /// <summary>
        /// Writes the value at a time the app has, on Clock's clock: within 1 s of now and not before the start, or
        /// InvalidArg. 0 is refused: Write(value) stamps now.
        /// </summary>
        public Status Write(in T value, long tNs)
        {
            if (tNs == 0) return Status.InvalidArg;
            fixed (T* p = &value) return (Status)recorder.AppWrite(slot, tNs, p, size);
        }
    }

    // How a struct becomes an app stream's declaration (docs/api/csharp.md, App streams).
    static class AppStreamLayout
    {
        static readonly Dictionary<Type, (string Type, int Bytes)> Plain = new Dictionary<Type, (string, int)>
        {
            [typeof(sbyte)] = ("i8", 1), [typeof(byte)] = ("u8", 1),
            [typeof(short)] = ("i16", 2), [typeof(ushort)] = ("u16", 2),
            [typeof(int)] = ("i32", 4), [typeof(uint)] = ("u32", 4),
            [typeof(long)] = ("i64", 8), [typeof(ulong)] = ("u64", 8),
            [typeof(float)] = ("f32", 4), [typeof(double)] = ("f64", 8),
            [typeof(Vector3)] = ("f32[3]", 12), [typeof(Quaternion)] = ("f32[4]", 16),
        };

        // The declaration's fields, in order, and the payload's size: the fields' bytes, with no padding between them.
        // Throws ArgumentException for what it cannot map.
        internal static JArray Fields(Type type, out int payloadBytes)
        {
            StructLayoutAttribute layout = type.StructLayoutAttribute;
            if (layout == null || layout.Value != LayoutKind.Sequential)
                throw new ArgumentException($"{type.Name}: an app stream's struct is [StructLayout(LayoutKind.Sequential)]");
            if (layout.Pack == 1)
                throw new ArgumentException($"{type.Name}: Pack = 1 is refused; order the fields by falling alignment instead");
            var fields = new JArray();
            int offset = 0, alignment = 8;
            foreach (FieldInfo f in type.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic))
            {
                (string kind, int bytes) = Map(type, f);
                int aligned = kind.StartsWith("f32") ? 4 : bytes;  // a Vector3, a Quaternion, a float buffer: their floats'
                if (aligned > alignment)
                    throw new ArgumentException($"{type.Name}.{f.Name}: {kind} after a smaller field: the fields go in order of falling " +
                                                "alignment (8-byte types, then 4, 2, 1), as the core checks");
                alignment = aligned;
                int at = (int)Marshal.OffsetOf(type, f.Name);
                if (at != offset)
                    throw new ArgumentException($"{type.Name}.{f.Name}: at byte {at}, not {offset}: the fields go in order of falling " +
                                                "alignment (8-byte types, then 4, 2, 1), so that there is no padding between them");
                offset += bytes;
                fields.Add(new JObject { ["name"] = SnakeCase(f.Name), ["type"] = kind });
            }
            if (fields.Count == 0) throw new ArgumentException($"{type.Name}: has no field");
            payloadBytes = offset;
            return fields;
        }

        static (string, int) Map(Type owner, FieldInfo f)
        {
            var buffer = f.GetCustomAttribute<FixedBufferAttribute>();
            if (buffer != null)
            {
                if (buffer.ElementType != typeof(float))
                    throw new ArgumentException($"{owner.Name}.{f.Name}: a fixed buffer is of float, recorded as f32[N]");
                return ($"f32[{buffer.Length}]", 4 * buffer.Length);
            }
            if (f.FieldType == typeof(Quaternion) && !SnakeCase(f.Name).EndsWith("_qxyzw"))
                throw new ArgumentException($"{owner.Name}.{f.Name}: a Quaternion's name ends in Qxyzw, the order of its parts");
            if (f.FieldType == typeof(bool))
                throw new ArgumentException($"{owner.Name}.{f.Name}: bool has no one size across the native boundary; use a byte");
            if (Plain.TryGetValue(f.FieldType, out (string, int) mapped)) return mapped;
            throw new ArgumentException($"{owner.Name}.{f.Name}: {f.FieldType.Name} cannot be recorded; use sbyte, byte, short, ushort, " +
                                        "int, uint, long, ulong, float, double, Vector3, Quaternion or a fixed float buffer. Text goes in marks.");
        }

        // TargetInWorldM is target_in_world_m: an underscore before each capital that does not follow one, digits kept.
        // A name beginning T_ keeps its T, as transforms are named (T_WorldHead is T_world_head).
        internal static string SnakeCase(string name)
        {
            var s = new StringBuilder(name.Length + 8);
            bool transform = name.StartsWith("T_", StringComparison.Ordinal);
            for (int i = 0; i < name.Length; ++i)
            {
                char c = name[i];
                if (i > 0 && char.IsUpper(c) && name[i - 1] != '_') s.Append('_');
                s.Append(i == 0 && transform ? c : char.ToLowerInvariant(c));
            }
            return s.ToString();
        }
    }
}
