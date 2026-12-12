using UnityEngine;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// The 1€ filter (Casiez, Roussel and Vogel, CHI 2012) for a Vector3: a low-pass filter whose cutoff rises with the
    /// speed of what it filters, so that it steadies a shaking pointer at rest and follows a quick move closely.
    /// </summary>
    public struct OneEuro
    {
        // The speed that raises the cutoff is itself filtered at this cutoff, in Hz, so that shaking does not raise it.
        const float SpeedHz = 1;

        Vector3 value, speed;
        bool started;

        /// <summary>
        /// The next filtered value. minHz is the cutoff at rest, and beta how much it rises per unit of speed per second;
        /// seconds is the time since the last value. The first value, and any after Reset, passes as it is.
        /// </summary>
        public Vector3 Filter(Vector3 raw, float seconds, float minHz, float beta)
        {
            if (!started || seconds <= 0)
            {
                started = true;
                value = raw;
                speed = Vector3.zero;
                return raw;
            }
            speed = Vector3.Lerp(speed, (raw - value) / seconds, Alpha(SpeedHz, seconds));
            value = Vector3.Lerp(value, raw, Alpha(minHz + beta * speed.magnitude, seconds));
            return value;
        }

        /// <summary>Starts again from the next value, as when tracking comes back.</summary>
        public void Reset() => started = false;

        static float Alpha(float hz, float seconds) => 1 / (1 + 1 / (2 * Mathf.PI * hz * seconds));
    }
}
