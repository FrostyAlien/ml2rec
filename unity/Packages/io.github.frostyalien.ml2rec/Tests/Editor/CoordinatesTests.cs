using Ml2Rec.Native;
using NUnit.Framework;
using UnityEngine;

namespace Ml2Rec.Tests
{
    public sealed class CoordinatesTests
    {
        static void AreClose(Vector3 a, Vector3 b) => Assert.Less((a - b).magnitude, 1e-5f, $"{a} {b}");

        [Test]
        public void TurnsAVectorAsTheConvertedRotationDoes()
        {
            // In OpenXR's axes: a quarter turn about y (up) takes -z (forwards) to -x (left).
            var left = new Quaternion(0, Mathf.Sin(Mathf.PI / 4), 0, Mathf.Cos(Mathf.PI / 4));
            AreClose(Vector3.left, Coordinates.Convert(left) * Vector3.forward);
            var q = Quaternion.Euler(10, 20, 30);
            var v = new Vector3(1, 2, 3);
            AreClose(Coordinates.Convert(q * v), Coordinates.Convert(q) * Coordinates.Convert(v));
        }

        [Test]
        public unsafe void AGazeSampleHasTheRecordingsNumbers()
        {
            var n = new NativeGazeSample { TNs = 5, Flags = 3, Confidence = 2 };
            n.OriginInHeadM[0] = 1;
            n.OriginInHeadM[2] = -2;
            n.DirectionInWorld[2] = -1;
            n.PupilDiameter[1] = 0.004f;
            GazeSample s = GazeSample.From(n);
            Assert.AreEqual(5, s.TNs);
            Assert.IsTrue(s.Valid && s.WorldValid);
            AreClose(new Vector3(1, 0, -2), s.OriginInHead);
            AreClose(new Vector3(0, 0, -1), s.DirectionInWorld);
            Assert.AreEqual(0.004f, s.RightPupilDiameter);
            Assert.IsFalse(GazeSample.From(new NativeGazeSample { Flags = 1 }).WorldValid);
        }
    }
}
