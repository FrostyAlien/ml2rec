using UnityEngine;

namespace Ml2Rec
{
    /// <summary>A configuration kept in the project: its Inspector shows what it records and what that costs.</summary>
    [CreateAssetMenu(menuName = "ml2rec/Recording Config", fileName = "RecordingConfig")]
    public sealed class RecordingConfigAsset : ScriptableObject
    {
        /// <summary>The configuration document, as RecordingConfig.FromJson reads it.</summary>
        [TextArea(3, 20)]
        public string Json = "{\"version\": 1, \"preset\": \"cv_mr\", \"streams\": {}}";

        /// <summary>The configuration, to change or to pass to Recorder.Configure.</summary>
        public RecordingConfig ToConfig() => RecordingConfig.FromJson(Json);
    }
}
