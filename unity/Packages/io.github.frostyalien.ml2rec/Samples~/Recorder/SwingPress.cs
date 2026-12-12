using UnityEngine;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// Turns a press's value, 0 to 1 (a trigger's pull, how closed a pinch is), into presses: a press is a rise of swing
    /// to at least pressAt from the lowest value since the last press, and it lets go at a fall of swing from its highest.
    /// Fixed press and release points do not do for a hand on ML2: between pinches its pinchValue rests anywhere from 0
    /// to about 0.8, and in a pinch it reaches 0.85 to 1 (measured on the headset), so a hand resting high never let go.
    /// </summary>
    public struct SwingPress
    {
        readonly float pressAt, swing;
        float low, high;

        public SwingPress(float pressAt, float swing)
        {
            this.pressAt = pressAt;
            this.swing = swing;
            low = 1;
            high = 0;
            Down = false;
        }

        /// <summary>True from a press until it lets go.</summary>
        public bool Down { get; private set; }

        /// <summary>Takes the next value, and says whether it pressed or let go.</summary>
        public void Next(float value, out bool pressed, out bool released)
        {
            pressed = released = false;
            if (Down)
            {
                high = Mathf.Max(high, value);
                if (value > high - swing) return;
                Down = false;
                released = true;
                low = value;
            }
            else
            {
                low = Mathf.Min(low, value);
                if (value < pressAt || value < low + swing) return;
                Down = true;
                pressed = true;
                high = value;
            }
        }
    }
}
