using System.Collections.Generic;
using UnityEngine;
using UnityEngine.UI;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// Letter spacing for a one-line Text, which uGUI's Text lacks; the sign and the buttons are set in spaced
    /// capitals. It changes the mesh when the text changes, not every frame, and widens the text's preferred width.
    /// </summary>
    [RequireComponent(typeof(Text))]
    public sealed class Tracking : BaseMeshEffect, ILayoutElement
    {
        [Tooltip("Space added after each letter, in ems.")]
        [SerializeField] float em = 0.12f;

        // Meshes are changed on the main thread only.
        static readonly List<UIVertex> vertices = new List<UIVertex>();

        Text Text => (Text)graphic;

        public override void ModifyMesh(VertexHelper mesh)
        {
            if (!IsActive()) return;
            mesh.GetUIVertexStream(vertices);
            // Six vertices, two triangles, per letter.
            int letters = vertices.Count / 6;
            float step = em * Text.fontSize;
            float shift = Anchor(Text.alignment) * step * Mathf.Max(0, letters - 1);
            for (int i = 0; i < vertices.Count; ++i)
            {
                UIVertex vertex = vertices[i];
                vertex.position.x += step * (i / 6) - shift;
                vertices[i] = vertex;
            }
            mesh.Clear();
            mesh.AddUIVertexTriangleStream(vertices);
        }

        // 0 for left-aligned text, a half for centred, 1 for right-aligned: how much of the added width goes left.
        static float Anchor(TextAnchor alignment)
        {
            switch (alignment)
            {
                case TextAnchor.UpperCenter:
                case TextAnchor.MiddleCenter:
                case TextAnchor.LowerCenter:
                    return 0.5f;
                case TextAnchor.UpperRight:
                case TextAnchor.MiddleRight:
                case TextAnchor.LowerRight:
                    return 1;
                default:
                    return 0;
            }
        }

        public float preferredWidth
        {
            get
            {
                int letters = 0;
                foreach (char c in Text.text)
                    if (!char.IsWhiteSpace(c)) ++letters;
                return Text.preferredWidth + em * Text.fontSize * Mathf.Max(0, letters - 1);
            }
        }

        // The Text's own values hold for the rest.
        public float minWidth => -1;
        public float flexibleWidth => -1;
        public float minHeight => -1;
        public float preferredHeight => -1;
        public float flexibleHeight => -1;
        public int layoutPriority => 1;
        public void CalculateLayoutInputHorizontal() { }
        public void CalculateLayoutInputVertical() { }
    }
}
