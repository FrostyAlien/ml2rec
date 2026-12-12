using UnityEngine;
using UnityEngine.UI;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// The recording's running time, h:mm:ss, one Text per character in cells of fixed width: Barlow's figures differ
    /// in width, and a time in one Text would shift what follows it every second. Each cell takes a string made once,
    /// so showing the time allocates nothing.
    /// </summary>
    public sealed class ClockFace : MonoBehaviour
    {
        [Tooltip("h, colon, m, m, colon, s, s: Texts with no layout of their own.")]
        [SerializeField] Text[] cells = new Text[7];
        [Tooltip("The width of a figure's cell and of a colon's, in ems.")]
        [SerializeField] float figureEm = 0.5f, colonEm = 0.28f;

        static readonly string[] Figures = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9" };

        int shown = -1;
        bool hours = true;

        /// <summary>The whole seconds shown; -1 before the first.</summary>
        public int Shown => shown;

        public void Show(double seconds)
        {
            int s = Mathf.Max(0, (int)seconds);
            if (s == shown) return;
            shown = s;
            int h = s / 3600, m = s / 60 % 60;
            if (h > 0 != hours) Arrange(h > 0);
            cells[0].text = Figures[Mathf.Min(h, 9)];
            cells[2].text = Figures[m / 10];
            cells[3].text = Figures[m % 10];
            cells[5].text = Figures[s % 60 / 10];
            cells[6].text = Figures[s % 10];
        }

        void Awake() => Arrange(false);

        // Lays the cells out from the left, the hour's only from an hour on, and says how wide they are.
        void Arrange(bool withHours)
        {
            hours = withHours;
            float size = cells[6].fontSize, x = 0;
            for (int i = 0; i < cells.Length; ++i)
            {
                bool shownCell = withHours || i >= 2;
                cells[i].gameObject.SetActive(shownCell);
                if (!shownCell) continue;
                float width = (i == 1 || i == 4 ? colonEm : figureEm) * size;
                var rect = cells[i].rectTransform;
                rect.anchorMin = new Vector2(0, 0);
                rect.anchorMax = new Vector2(0, 1);
                rect.pivot = new Vector2(0, 0.5f);
                rect.anchoredPosition = new Vector2(x, 0);
                rect.sizeDelta = new Vector2(width, 0);
                x += width;
            }
            if (TryGetComponent(out LayoutElement layout)) layout.preferredWidth = x;
        }
    }
}
