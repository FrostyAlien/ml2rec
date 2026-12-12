using UnityEngine;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// The panel's colours. ML2's display adds light and cannot darken, so black is see-through and a dark plate shows
    /// as grey haze: the panel is text and outlines at two levels of white, and lamps.
    /// </summary>
    public static class Palette
    {
        public static readonly Color Full = Rgb(0xF2F2EE);
        // Bright enough to read in a lit room on the headset, and still clearly below Full.
        public static readonly Color Half = Rgb(0xADADA9);
        public static readonly Color Unlit = Rgb(0x3A3A38);
        public static readonly Color Red = Rgb(0xFF3B30);
        public static readonly Color Amber = Rgb(0xFFB21E);
        public static readonly Color Green = Rgb(0x3BE07A);

        public static Color Of(Lamp lamp)
        {
            switch (lamp)
            {
                case Lamp.Waiting: return Half;
                case Lamp.Green: return Green;
                case Lamp.Orange: return Amber;
                case Lamp.Red: return Red;
                default: return Unlit;
            }
        }

        static Color Rgb(int rgb) => new Color((rgb >> 16 & 255) / 255f, (rgb >> 8 & 255) / 255f, (rgb & 255) / 255f);
    }
}
