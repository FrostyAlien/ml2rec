// Configures this project for Magic Leap 2 and builds the device test and recorder sample APKs, from the menu
// or in batch mode:
//   Unity -batchmode -quit -projectPath unity -executeMethod Ml2Rec.ProjectSetup.Configure
//   Unity -batchmode -quit -projectPath unity -executeMethod Ml2Rec.ProjectSetup.BuildApk
//   Unity -batchmode -quit -projectPath unity -executeMethod Ml2Rec.ProjectSetup.BuildSampleApk
using System;
using System.IO;
using System.Xml;
using UnityEditor;
using UnityEditor.Android;
using UnityEditor.Build;
using UnityEditor.SceneManagement;
using UnityEditor.XR.Management;
using UnityEditor.XR.Management.Metadata;
using UnityEditor.XR.OpenXR.Features;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.SceneManagement;
using UnityEngine.XR.Management;
using UnityEngine.XR.OpenXR;

namespace Ml2Rec
{
    public static class ProjectSetup
    {
        const string ScenePath = "Assets/DeviceTest/DeviceTest.unity";
        const string ApkPath = "Builds/ml2rec-device-test.apk";
        const string SampleApkPath = "Builds/ml2rec-recorder-sample.apk";
        const string SampleAppId = "io.github.frostyalien.ml2rec.recorder";
        // The recorder sample takes hands as well as the controller: OpenXR's Hand Interaction Profile
        // (XR_EXT_hand_interaction), and Magic Leap's hand tracking permission, a normal one granted at install. The
        // device test app does not track hands.
        const string HandInteractionFeature = "com.unity.openxr.feature.input.handinteraction";
        const string HandTrackingPermission = "com.magicleap.permission.HAND_TRACKING";

        /// <summary>True while the recorder sample is being built.</summary>
        internal static bool BuildingSample { get; private set; }

        static readonly string[] Features =
        {
            "com.magicleap.openxr.feature.ml2",
            "com.magicleap.openxr.feature.rendering_extensions",
            "com.magicleap.openxr.feature.input.ml2controllerprofile",
            Ml2RecFeature.FeatureId,
        };

        [MenuItem("ml2rec/Configure project for Magic Leap 2")]
        public static void Configure()
        {
            EditorUserBuildSettings.SwitchActiveBuildTarget(BuildTargetGroup.Android, BuildTarget.Android);
            PlayerSettings.companyName = "ml2rec";
            PlayerSettings.productName = "ml2rec device test";
            PlayerSettings.SetApplicationIdentifier(NamedBuildTarget.Android, "io.github.frostyalien.ml2rec.sample");
            PlayerSettings.SetScriptingBackend(NamedBuildTarget.Android, ScriptingImplementation.IL2CPP);
            PlayerSettings.Android.targetArchitectures = AndroidArchitecture.X86_64;
            PlayerSettings.Android.minSdkVersion = AndroidSdkVersions.AndroidApiLevel29;
            PlayerSettings.Android.targetSdkVersion = (AndroidSdkVersions)29;
            PlayerSettings.Android.applicationEntry = AndroidApplicationEntry.Activity;
            PlayerSettings.SetUseDefaultGraphicsAPIs(BuildTarget.Android, false);
            PlayerSettings.SetGraphicsAPIs(BuildTarget.Android, new[] { GraphicsDeviceType.Vulkan });
            PlayerSettings.enableFrameTimingStats = true;
            // ML2's GPU takes DXT; the OpenXR validation for Magic Leap fails the build otherwise.
            EditorUserBuildSettings.androidBuildSubtarget = MobileTextureSubtarget.DXT;
            PlayerSettings.Android.textureCompressionFormats = new[] { TextureCompressionFormat.DXTC };
            PlayerSettings.defaultInterfaceOrientation = UIOrientation.LandscapeLeft;
            // Both input backends: the OpenXR controller reaches the recorder sample through the Input System.
            var player = new SerializedObject(Unsupported.GetSerializedAssetInterfaceSingleton("PlayerSettings"));
            player.FindProperty("activeInputHandler").intValue = 2;
            player.ApplyModifiedPropertiesWithoutUndo();

            ConfigureXr();
            CreateScene();
            AssetDatabase.SaveAssets();
            Debug.Log("[ml2rec] project configured");
        }

        static void ConfigureXr()
        {
            if (!EditorBuildSettings.TryGetConfigObject(XRGeneralSettings.k_SettingsKey, out XRGeneralSettingsPerBuildTarget perTarget))
            {
                perTarget = ScriptableObject.CreateInstance<XRGeneralSettingsPerBuildTarget>();
                Directory.CreateDirectory("Assets/XR");
                AssetDatabase.CreateAsset(perTarget, "Assets/XR/XRGeneralSettingsPerBuildTarget.asset");
                EditorBuildSettings.AddConfigObject(XRGeneralSettings.k_SettingsKey, perTarget, true);
            }
            if (!perTarget.HasSettingsForBuildTarget(BuildTargetGroup.Android)) perTarget.CreateDefaultSettingsForBuildTarget(BuildTargetGroup.Android);
            if (!perTarget.HasManagerSettingsForBuildTarget(BuildTargetGroup.Android)) perTarget.CreateDefaultManagerSettingsForBuildTarget(BuildTargetGroup.Android);
            XRManagerSettings manager = perTarget.ManagerSettingsForBuildTarget(BuildTargetGroup.Android);
            XRPackageMetadataStore.AssignLoader(manager, typeof(OpenXRLoader).FullName, BuildTargetGroup.Android);
            perTarget.SettingsForBuildTarget(BuildTargetGroup.Android).InitManagerOnStart = true;

            // A fresh project has no feature instances until they are refreshed.
            FeatureHelpers.RefreshFeatures(BuildTargetGroup.Android);
            OpenXRSettings settings = OpenXRSettings.GetSettingsForBuildTargetGroup(BuildTargetGroup.Android);
            foreach (string id in Features)
            {
                var feature = FeatureHelpers.GetFeatureWithIdForBuildTarget(BuildTargetGroup.Android, id);
                if (feature == null)
                {
                    Debug.LogWarning("[ml2rec] OpenXR feature not found: " + id);
                    continue;
                }
                feature.enabled = true;
                EditorUtility.SetDirty(feature);
            }
            EditorUtility.SetDirty(settings);
        }

        static void CreateScene()
        {
            Scene scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);
            var camera = new GameObject("Main Camera") { tag = "MainCamera" };
            var c = camera.AddComponent<Camera>();
            c.clearFlags = CameraClearFlags.SolidColor;
            c.backgroundColor = new Color(0, 0, 0, 0);  // transparent on ML2's additive display
            c.nearClipPlane = 0.1f;
            new GameObject("DeviceTestApp").AddComponent<DeviceTest.DeviceTestApp>();
            EditorSceneManager.SaveScene(scene, ScenePath);
            EditorBuildSettings.scenes = new[] { new EditorBuildSettingsScene(ScenePath, true) };
        }

        [MenuItem("ml2rec/Build device test APK")]
        public static void BuildApk() => Exit(Build(ScenePath, ApkPath));

        [MenuItem("ml2rec/Build recorder sample APK")]
        public static void BuildSampleApk()
        {
            // Its own app, so that it installs next to the device test app.
            string id = PlayerSettings.GetApplicationIdentifier(NamedBuildTarget.Android), name = PlayerSettings.productName;
            PlayerSettings.SetApplicationIdentifier(NamedBuildTarget.Android, SampleAppId);
            PlayerSettings.productName = "ml2rec recorder";
            var hands = FeatureHelpers.GetFeatureWithIdForBuildTarget(BuildTargetGroup.Android, HandInteractionFeature);
            if (hands == null) throw new BuildFailedException("OpenXR feature not found: " + HandInteractionFeature);
            bool handsBefore = hands.enabled;
            bool built;
            try
            {
                hands.enabled = true;
                BuildingSample = true;
                built = Build(RecorderSampleScene.ScenePath, SampleApkPath);
            }
            finally
            {
                BuildingSample = false;
                hands.enabled = handsBefore;
                PlayerSettings.SetApplicationIdentifier(NamedBuildTarget.Android, id);
                PlayerSettings.productName = name;
            }
            Exit(built);
        }

        static bool Build(string scene, string apk)
        {
            string lib = "Packages/io.github.frostyalien.ml2rec/Runtime/Plugins/Android/x86_64/libml2rec.so";
            if (!File.Exists(lib)) throw new BuildFailedException(lib + " is missing; run unity/build_native.sh first");
            Directory.CreateDirectory(Path.GetDirectoryName(apk));
            var options = new BuildPlayerOptions
            {
                scenes = new[] { scene },
                locationPathName = apk,
                target = BuildTarget.Android,
                targetGroup = BuildTargetGroup.Android,
                options = BuildOptions.None,
            };
            var report = BuildPipeline.BuildPlayer(options);
            Debug.Log($"[ml2rec] build {report.summary.result}: {report.summary.totalSize} bytes, {report.summary.totalErrors} errors");
            return report.summary.result == UnityEditor.Build.Reporting.BuildResult.Succeeded;
        }

        static void Exit(bool built)
        {
            if (Application.isBatchMode) EditorApplication.Exit(built ? 0 : 1);
        }

        /// <summary>Declares the hand tracking permission in the recorder sample's Gradle manifest.</summary>
        sealed class SampleManifest : IPostGenerateGradleAndroidProject
        {
            public int callbackOrder => 101;

            public void OnPostGenerateGradleAndroidProject(string path)
            {
                if (!BuildingSample) return;
                string manifest = Path.Combine(path, "src", "main", "AndroidManifest.xml");
                const string android = "http://schemas.android.com/apk/res/android";
                var doc = new XmlDocument();
                doc.Load(manifest);
                foreach (XmlNode node in doc.DocumentElement.SelectNodes("uses-permission"))
                    if (((XmlElement)node).GetAttribute("name", android) == HandTrackingPermission) return;
                XmlElement permission = doc.CreateElement("uses-permission");
                permission.SetAttribute("name", android, HandTrackingPermission);
                doc.DocumentElement.AppendChild(permission);
                doc.Save(manifest);
            }
        }
    }
}
