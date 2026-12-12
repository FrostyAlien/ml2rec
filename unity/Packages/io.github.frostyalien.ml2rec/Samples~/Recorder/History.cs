using System;

namespace Ml2Rec.Samples
{
    /// <summary>The last values of a measure, oldest first, for a graph. Allocates only when made.</summary>
    public sealed class History
    {
        readonly float[] values;
        int next, count;

        public History(int capacity) => values = new float[capacity];

        public int Capacity => values.Length;
        public int Count => count;

        /// <summary>The i-th value kept, counting from the oldest.</summary>
        public float this[int i] => values[(next - count + i + values.Length) % values.Length];

        /// <summary>Keeps a value, forgetting the oldest when full.</summary>
        public void Add(float value)
        {
            values[next] = value;
            next = (next + 1) % values.Length;
            if (count < values.Length) ++count;
        }

        /// <summary>The largest value kept; 0 when none is.</summary>
        public float Max()
        {
            float max = 0;
            for (int i = 0; i < count; ++i) max = Math.Max(max, this[i]);
            return max;
        }

        public void Clear() => next = count = 0;
    }
}
