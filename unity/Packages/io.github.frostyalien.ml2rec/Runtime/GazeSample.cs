using Ml2Rec.Native;
using UnityEngine;

namespace Ml2Rec
{
    /// <summary>
    /// One gaze sample, with the recording's numbers: OpenXR's axes (x right, y up, z backwards), and `world`
    /// for the world ray. To draw at it, convert with WorldSpace.TryToUnity.
    /// </summary>
    public struct GazeSample
    {
        /// <summary>When the eyes were there, on Clock's clock.</summary>
        public long TNs;
        /// <summary>Whether the tracker gave a gaze. An unworn headset gives valid gaze at low confidence.</summary>
        public bool Valid;
        /// <summary>0 low, 1 medium, 2 high.</summary>
        public int Confidence;
        /// <summary>In the head's frame, OpenXR's VIEW space. Coordinates.Convert turns them into Unity's axes.</summary>
        public Vector3 OriginInHead, DirectionInHead;
        /// <summary>In `world`, the recording's OpenXR space: the eye_gaze stream's gaze_origin_in_world_m and gaze_direction_in_world.</summary>
        public Vector3 OriginInWorld, DirectionInWorld;
        /// <summary>Whether the two above are known: false while the head is not located in `world`.</summary>
        public bool WorldValid;
        /// <summary>NaN if not valid. About 80 ms older than the gaze: the tracker's eye data comes later.</summary>
        public float LeftOpenness, RightOpenness;
        /// <summary>Like the openness. Its unit is not documented by the SDK.</summary>
        public float LeftPupilDiameter, RightPupilDiameter;

        internal static unsafe GazeSample From(in NativeGazeSample n)
        {
            fixed (NativeGazeSample* p = &n)
            {
                return new GazeSample
                {
                    TNs = p->TNs,
                    Valid = (p->Flags & 1) != 0,
                    WorldValid = (p->Flags & 2) != 0,
                    Confidence = (int)p->Confidence,
                    OriginInHead = Coordinates.Read(p->OriginInHeadM),
                    DirectionInHead = Coordinates.Read(p->DirectionInHead),
                    OriginInWorld = Coordinates.Read(p->OriginInWorldM),
                    DirectionInWorld = Coordinates.Read(p->DirectionInWorld),
                    LeftOpenness = p->Openness[0],
                    RightOpenness = p->Openness[1],
                    LeftPupilDiameter = p->PupilDiameter[0],
                    RightPupilDiameter = p->PupilDiameter[1],
                };
            }
        }
    }
}
