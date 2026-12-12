using UnityEngine;

namespace Ml2Rec
{
    /// <summary>Between OpenXR's axes, which recordings have, and Unity's: z is the other way round.</summary>
    public static class Coordinates
    {
        /// <summary>A position or a direction. The same in either direction.</summary>
        public static Vector3 Convert(Vector3 v) => new Vector3(v.x, v.y, -v.z);

        /// <summary>The same in either direction.</summary>
        public static Quaternion Convert(Quaternion q) => new Quaternion(-q.x, -q.y, q.z, q.w);

        internal static unsafe Vector3 Read(float* v) => new Vector3(v[0], v[1], v[2]);
    }
}
