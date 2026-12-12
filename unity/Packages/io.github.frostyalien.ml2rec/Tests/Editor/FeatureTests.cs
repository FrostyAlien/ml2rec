using System;
using System.Linq;
using NUnit.Framework;

namespace Ml2Rec.Tests
{
    public sealed class FeatureTests
    {
        // Read by name: the attribute is in an editor assembly of the OpenXR package.
        static string[] Extensions()
        {
            Attribute feature = Attribute.GetCustomAttributes(typeof(Ml2RecFeature)).Single(a => a.GetType().Name == "OpenXRFeatureAttribute");
            var strings = (string)feature.GetType().GetField("OpenxrExtensionStrings").GetValue(feature);
            return strings.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        }

        [Test]
        public void RequestsTheUnboundedSpace()
        {
            // Without it the runtime refuses to make the space, and `world` falls back to LOCAL.
            CollectionAssert.Contains(Extensions(), "XR_MSFT_unbounded_reference_space");
        }
    }
}
