using Ml2Rec.Native;
using Unity.XR.CoreUtils;
using UnityEngine;

namespace Ml2Rec
{
    /// <summary>
    /// Converts between Unity's world and `world`, the OpenXR space that recordings and the live gaze and
    /// frames use: Unity's world, to the tracking space through the XR Origin, to OpenXR's axes, to `world`
    /// through where the app's space lies in it now, and back. TryFromUnity before you record a position,
    /// in an event's payload or a tag; TryToUnity to draw at a live gaze or camera pose.
    /// </summary>
    public static class WorldSpace
    {
        /// <summary>
        /// A position in Unity's world, in `world`. The result has OpenXR's axes (x right, y up, z
        /// backwards): store it, do not use it in the scene. origin: the scene's XR Origin, or null when the
        /// camera has none and Unity's world is its tracking space. False while OpenXR cannot locate the
        /// app's space (no session, tracking lost), and outside a Magic Leap 2 player. On the main thread when
        /// an origin is given, since it reads its Transform; on another thread, pass TrackingSpaceToUnity(origin),
        /// taken on the main thread. It calls the runtime only after a space changed.
        /// </summary>
        public static bool TryFromUnity(Vector3 position, XROrigin origin, out Vector3 inWorld) =>
            TryFromUnity(position, TrackingSpaceToUnity(origin), out inWorld);

        /// <summary>Like the position's, for a pose.</summary>
        public static bool TryFromUnity(Pose pose, XROrigin origin, out Pose inWorld) =>
            TryFromUnity(pose, TrackingSpaceToUnity(origin), out inWorld);

        /// <summary>
        /// A position in `world`, with OpenXR's axes, in Unity's world: the reverse of TryFromUnity. Same
        /// arguments, failures and threads.
        /// </summary>
        public static bool TryToUnity(Vector3 inWorld, XROrigin origin, out Vector3 position) =>
            TryToUnity(inWorld, TrackingSpaceToUnity(origin), out position);

        /// <summary>Like the position's, for a pose.</summary>
        public static bool TryToUnity(Pose inWorld, XROrigin origin, out Pose pose) =>
            TryToUnity(inWorld, TrackingSpaceToUnity(origin), out pose);

        /// <summary>Like the position's, for a ray such as the gaze: new Ray(OriginInWorld, DirectionInWorld).</summary>
        public static bool TryToUnity(Ray inWorld, XROrigin origin, out Ray ray) =>
            TryToUnity(inWorld, TrackingSpaceToUnity(origin), out ray);

        /// <summary>
        /// Unity's tracking space in its world: the XR Origin's Camera Offset, below which the camera's pose is
        /// applied; the identity for no origin. Main thread. Take it once a frame for the overloads that take
        /// it, which run on any thread; it changes when the origin moves.
        /// </summary>
        public static Matrix4x4 TrackingSpaceToUnity(XROrigin origin)
        {
            if (origin == null) return Matrix4x4.identity;
            Transform space = origin.CameraFloorOffsetObject != null ? origin.CameraFloorOffsetObject.transform : origin.transform;
            return space.localToWorldMatrix;
        }

        /// <summary>Like the XR Origin's, with the tracking space from TrackingSpaceToUnity. Any thread.</summary>
        public static bool TryFromUnity(Vector3 position, Matrix4x4 trackingToUnity, out Vector3 inWorld)
        {
            inWorld = default;
            if (!TryGetAppInWorld(out Pose appInWorld)) return false;
            inWorld = FromUnity(position, trackingToUnity, appInWorld);
            return true;
        }

        /// <summary>Like the XR Origin's, with the tracking space from TrackingSpaceToUnity. Any thread.</summary>
        public static bool TryFromUnity(Pose pose, Matrix4x4 trackingToUnity, out Pose inWorld)
        {
            inWorld = default;
            if (!TryGetAppInWorld(out Pose appInWorld)) return false;
            inWorld = FromUnity(pose, trackingToUnity, appInWorld);
            return true;
        }

        /// <summary>Like the XR Origin's, with the tracking space from TrackingSpaceToUnity. Any thread.</summary>
        public static bool TryToUnity(Vector3 inWorld, Matrix4x4 trackingToUnity, out Vector3 position)
        {
            position = default;
            if (!TryGetAppInWorld(out Pose appInWorld)) return false;
            position = ToUnity(inWorld, trackingToUnity, appInWorld);
            return true;
        }

        /// <summary>Like the XR Origin's, with the tracking space from TrackingSpaceToUnity. Any thread.</summary>
        public static bool TryToUnity(Pose inWorld, Matrix4x4 trackingToUnity, out Pose pose)
        {
            pose = default;
            if (!TryGetAppInWorld(out Pose appInWorld)) return false;
            pose = ToUnity(inWorld, trackingToUnity, appInWorld);
            return true;
        }

        /// <summary>Like the XR Origin's, with the tracking space from TrackingSpaceToUnity. Any thread.</summary>
        public static bool TryToUnity(Ray inWorld, Matrix4x4 trackingToUnity, out Ray ray)
        {
            ray = default;
            if (!TryGetAppInWorld(out Pose appInWorld)) return false;
            ray = ToUnity(inWorld, trackingToUnity, appInWorld);
            return true;
        }

        static unsafe bool TryGetAppInWorld(out Pose appInWorld)
        {
            appInWorld = default;
            if (!NativeMethods.Available) return false;
            float* t = stackalloc float[3];
            float* q = stackalloc float[4];
            if (NativeMethods.ml2rec_xr_world_from_app(t, q) != 0) return false;
            appInWorld = new Pose(new Vector3(t[0], t[1], t[2]), new Quaternion(q[0], q[1], q[2], q[3]));
            return true;
        }

        // appInWorld is T_world_app in OpenXR's axes; the quaternion algebra is the same in either.
        // trackingToUnity may scale; directions and rotations are not scaled, as Transform's are not.
        internal static Vector3 FromUnity(Vector3 position, Matrix4x4 trackingToUnity, Pose appInWorld)
        {
            Vector3 tracking = trackingToUnity.inverse.MultiplyPoint3x4(position);
            return appInWorld.rotation * Coordinates.Convert(tracking) + appInWorld.position;
        }

        internal static Pose FromUnity(Pose pose, Matrix4x4 trackingToUnity, Pose appInWorld)
        {
            Quaternion tracking = Quaternion.Inverse(trackingToUnity.rotation) * pose.rotation;
            return new Pose(FromUnity(pose.position, trackingToUnity, appInWorld), appInWorld.rotation * Coordinates.Convert(tracking));
        }

        internal static Vector3 ToUnity(Vector3 inWorld, Matrix4x4 trackingToUnity, Pose appInWorld)
        {
            Vector3 tracking = Coordinates.Convert(Quaternion.Inverse(appInWorld.rotation) * (inWorld - appInWorld.position));
            return trackingToUnity.MultiplyPoint3x4(tracking);
        }

        internal static Pose ToUnity(Pose inWorld, Matrix4x4 trackingToUnity, Pose appInWorld)
        {
            Quaternion tracking = Coordinates.Convert(Quaternion.Inverse(appInWorld.rotation) * inWorld.rotation);
            return new Pose(ToUnity(inWorld.position, trackingToUnity, appInWorld), trackingToUnity.rotation * tracking);
        }

        internal static Ray ToUnity(Ray inWorld, Matrix4x4 trackingToUnity, Pose appInWorld)
        {
            Vector3 tracking = Coordinates.Convert(Quaternion.Inverse(appInWorld.rotation) * inWorld.direction);
            return new Ray(ToUnity(inWorld.origin, trackingToUnity, appInWorld), trackingToUnity.rotation * tracking);
        }
    }
}
