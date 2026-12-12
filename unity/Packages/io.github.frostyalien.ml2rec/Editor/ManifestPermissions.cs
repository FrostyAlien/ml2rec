using System.IO;
using System.Xml;
using UnityEditor.Android;

namespace Ml2Rec.Editor
{
    /// <summary>Declares the permissions ml2rec's streams can ask for in the Gradle manifest.</summary>
    sealed class ManifestPermissions : IPostGenerateGradleAndroidProject
    {
        static readonly string[] Declared =
        {
            Permissions.Camera,
            Permissions.EyeTracking,
            Permissions.PupilSize,
        };

        public int callbackOrder => 100;

        public void OnPostGenerateGradleAndroidProject(string path)
        {
            string manifest = Path.Combine(path, "src", "main", "AndroidManifest.xml");
            if (!File.Exists(manifest)) return;
            const string android = "http://schemas.android.com/apk/res/android";
            var doc = new XmlDocument();
            doc.Load(manifest);
            XmlElement root = doc.DocumentElement;
            foreach (string permission in Declared)
            {
                bool present = false;
                foreach (XmlNode node in root.SelectNodes("uses-permission"))
                    present |= ((XmlElement)node).GetAttribute("name", android) == permission;
                if (present) continue;
                XmlElement e = doc.CreateElement("uses-permission");
                e.SetAttribute("name", android, permission);
                root.AppendChild(e);
            }
            doc.Save(manifest);
        }
    }
}
