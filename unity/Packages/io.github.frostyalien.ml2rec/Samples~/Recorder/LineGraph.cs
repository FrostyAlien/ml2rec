using UnityEngine;
using UnityEngine.UI;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// A History as a line, the newest on the right, on a baseline, with a line across at a mark such as a budget. The
    /// line takes another colour where it is above the mark. It is a line, not bars: bars as narrow as a graph this
    /// small needs are too thin and dense to read on ML2's display. The mesh is made again only when Show is called.
    /// </summary>
    [RequireComponent(typeof(CanvasRenderer))]
    public sealed class LineGraph : MaskableGraphic
    {
        [SerializeField] Color lineColor = Palette.Full;
        [Tooltip("For the line above the mark.")]
        [SerializeField] Color overColor = Palette.Amber;
        [SerializeField] Color markColor = Palette.Amber;
        [SerializeField] Color baseColor = Palette.Half;
        [Tooltip("The line's width, in canvas units.")]
        [SerializeField] float lineWidth = 2;

        History history;
        float top, mark;

        /// <summary>Draws values on a scale from 0 to top, values above it cut at the top, and the line across at mark.</summary>
        public void Show(History values, float scaleTop, float markAt)
        {
            history = values;
            top = scaleTop;
            mark = markAt;
            SetVerticesDirty();
        }

        protected override void OnPopulateMesh(VertexHelper vh)
        {
            vh.Clear();
            Rect r = GetPixelAdjustedRect();
            Quad(vh, r.xMin, r.yMin, r.xMax, r.yMin + 1, baseColor);
            if (history == null || history.Count == 0 || top <= 0) return;
            if (mark > 0 && mark <= top)
            {
                float y = r.yMin + mark / top * r.height;
                Quad(vh, r.xMin, y - 0.5f, r.xMax, y + 0.5f, markColor);
            }
            float half = lineWidth / 2;
            float step = (r.width - lineWidth) / Mathf.Max(1, history.Capacity - 1);
            int empty = history.Capacity - history.Count;
            Vector2 previous = default;
            for (int i = 0; i < history.Count; ++i)
            {
                float value = history[i];
                var point = new Vector2(r.xMin + half + (empty + i) * step, r.yMin + half + Mathf.Clamp01(value / top) * (r.height - lineWidth));
                Color32 color = mark > 0 && (value > mark || i > 0 && history[i - 1] > mark) ? overColor : lineColor;
                // A square at each point fills the joint between two segments.
                Quad(vh, point.x - half, point.y - half, point.x + half, point.y + half, color);
                if (i > 0) Segment(vh, previous, point, half, color);
                previous = point;
            }
        }

        static void Segment(VertexHelper vh, Vector2 from, Vector2 to, float half, Color32 color)
        {
            Vector2 along = to - from;
            if (along.sqrMagnitude < 1e-6f) return;
            Vector2 side = new Vector2(-along.y, along.x).normalized * half;
            int first = vh.currentVertCount;
            vh.AddVert(from + side, color, Vector2.zero);
            vh.AddVert(to + side, color, Vector2.zero);
            vh.AddVert(to - side, color, Vector2.zero);
            vh.AddVert(from - side, color, Vector2.zero);
            vh.AddTriangle(first, first + 1, first + 2);
            vh.AddTriangle(first + 2, first + 3, first);
        }

        static void Quad(VertexHelper vh, float x0, float y0, float x1, float y1, Color32 color)
        {
            int first = vh.currentVertCount;
            vh.AddVert(new Vector3(x0, y0), color, Vector2.zero);
            vh.AddVert(new Vector3(x0, y1), color, Vector2.zero);
            vh.AddVert(new Vector3(x1, y1), color, Vector2.zero);
            vh.AddVert(new Vector3(x1, y0), color, Vector2.zero);
            vh.AddTriangle(first, first + 1, first + 2);
            vh.AddTriangle(first + 2, first + 3, first);
        }
    }
}
