using UnityEngine;

namespace Ml2Rec.Samples
{
    /// <summary>Where a ray meets a flat rectangle, such as a world-space canvas or a button on it.</summary>
    public static class PanelHit
    {
        /// <summary>
        /// True if the ray meets the rectangle from its front, the side a world-space canvas is read from: looking
        /// along its forward axis. local is the point in the rectangle's own coordinates (RectTransform.rect's), and
        /// distance how far along the ray it is.
        /// </summary>
        public static bool TryHit(Ray ray, Matrix4x4 worldToLocal, Rect rect, out Vector2 local, out float distance)
        {
            Vector3 origin = worldToLocal.MultiplyPoint3x4(ray.origin);
            Vector3 direction = worldToLocal.MultiplyVector(ray.direction);
            local = default;
            distance = 0;
            if (origin.z >= 0 || direction.z <= 0) return false;
            // An affine map keeps a ray's parameter, and Ray.direction has unit length.
            distance = -origin.z / direction.z;
            local = new Vector2(origin.x + direction.x * distance, origin.y + direction.y * distance);
            return rect.Contains(local);
        }
    }
}
