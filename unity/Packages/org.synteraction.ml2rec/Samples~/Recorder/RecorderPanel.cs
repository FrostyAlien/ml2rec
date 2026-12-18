using System;
using System.Collections.Generic;
using UnityEngine;
using UnityEngine.UI;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// Draws the recorder: a panel that shows one view at a time (ready, recording, details) and, while recording,
    /// shrinks to a chip that stays at the top left of the wearer's view, opens in front of the wearer again when the
    /// chip is pressed, and stops the recording from the chip's stop button; and the performance card, which the panel
    /// turns on and off. RecorderSample says what to show and handles the buttons' events; this class only draws, moves
    /// between the views, and asks for a second press before Discard.
    /// </summary>
    public sealed class RecorderPanel : MonoBehaviour
    {
        [SerializeField] PanelPlace place;

        [Header("Views")]
        [SerializeField] GameObject ready;
        [SerializeField] GameObject recording;
        [SerializeField] GameObject details;
        [SerializeField] GameObject chip;
        [Tooltip("The outline round the open views.")]
        [SerializeField] GameObject frame;

        [Header("Ready")]
        [Tooltip("The sign beside the name: READY, or what the recorder is busy with.")]
        [SerializeField] Text sign;
        [Tooltip("A preset's row, copied for each: a Button with children Name, Description (Text) and Outline.")]
        [SerializeField] RectTransform presetRow;
        [SerializeField] Text facts;
        [Tooltip("The consent and protocol a recording will carry.")]
        [SerializeField] Text readyConsent;
        [SerializeField] Text warnings;
        [SerializeField] Text readyMessage;
        [SerializeField] Button record;
        [Tooltip("The last recording: what was saved, its folder and how it went.")]
        [SerializeField] GameObject last;
        [SerializeField] Text lastRecording;
        [SerializeField] Text lastFolder;
        [SerializeField] Image verdictLamp;
        [SerializeField] Text verdictText;
        [Tooltip("Deletes the last recording, on a second press.")]
        [SerializeField] Button readyDiscard;
        [SerializeField] Button readyDetails;

        [Header("Recording")]
        [Tooltip("Shrinks the open panel to the chip.")]
        [SerializeField] Button hide;
        [Tooltip("The chip's and the recording view's.")]
        [SerializeField] ClockFace[] clocks;
        [Tooltip("How many problems, on the chip, in the worst one's colour; shown only while there are problems.")]
        [SerializeField] Text chipWord;
        [Tooltip("The chip's stop button, which stops the recording as Stop does.")]
        [SerializeField] Button chipStop;
        [SerializeField] Text sizeAndPreset;
        [Tooltip("A problem's row: children Lamp (Image) and Text.")]
        [SerializeField] RectTransform[] problemRows;
        [SerializeField] Image okLamp;
        [SerializeField] Text okText;
        [SerializeField] Text recordingMessage;
        [SerializeField] Button stop;
        [SerializeField] Button recordingDetails;

        [Header("Details")]
        [SerializeField] Text detailsTitle;
        [Tooltip("A stream's row, copied for each: children Lamp (Image), Label and Detail (Text). Its height is fixed.")]
        [SerializeField] RectTransform streamRow;
        [Tooltip("The list the rows are in, which scrolls.")]
        [SerializeField] ScrollRect streamList;
        [Tooltip("How many rows the list shows at once; the rest scroll into view.")]
        [SerializeField] int rowsShown = 12;
        [SerializeField] GameObject noStreams;
        [SerializeField] Image writerLamp;
        [SerializeField] Text writer;
        [SerializeField] Text session;
        [SerializeField] Button back;

        [Header("Performance")]
        [Tooltip("Turn the performance card on and off, on the ready view and in Details: Buttons with a child Text.")]
        [SerializeField] Button[] cardToggles;
        [SerializeField] PerformanceCard card;

        enum View { Ready, Recording, Details, Chip }

        // Discard deletes the recording, and nothing brings it back: its first press only asks for a second one, within
        // this many seconds.
        const double DiscardSeconds = 3;

        public event Action<int> PresetChosen;
        public event Action RecordPressed, StopPressed, DiscardPressed;

        readonly List<(Button button, Text name, Text description, GameObject outline)> presets = new List<(Button, Text, Text, GameObject)>();
        readonly List<(Image lamp, Text detail)> streams = new List<(Image, Text)>();
        readonly List<GameObject> streamRows = new List<GameObject>();
        (Image lamp, Text text)[] problems;
        Text[] cardToggleTexts;
        Text discardText;
        bool discardAsked;
        double discardAskedAt;
        View view;
        bool isRecording;
        Text liveSign, recordSign;
        LiveCameraState? shownCamera;

        void Awake()
        {
            problems = new (Image, Text)[problemRows.Length];
            for (int i = 0; i < problemRows.Length; ++i)
                problems[i] = (problemRows[i].Find("Lamp").GetComponent<Image>(), problemRows[i].Find("Text").GetComponent<Text>());
            record.onClick.AddListener(() => RecordPressed?.Invoke());
            stop.onClick.AddListener(() => StopPressed?.Invoke());
            chipStop.onClick.AddListener(() => StopPressed?.Invoke());
            discardText = readyDiscard.transform.Find("Text").GetComponent<Text>();
            readyDiscard.onClick.AddListener(PressDiscard);
            readyDetails.onClick.AddListener(() => Show(View.Details));
            recordingDetails.onClick.AddListener(() => Show(View.Details));
            back.onClick.AddListener(() => Show(isRecording ? View.Recording : View.Ready));
            cardToggleTexts = new Text[cardToggles.Length];
            for (int i = 0; i < cardToggles.Length; ++i)
            {
                cardToggleTexts[i] = cardToggles[i].transform.Find("Text").GetComponent<Text>();
                cardToggles[i].onClick.AddListener(() => ShowCard(!CardShown));
            }
            hide.onClick.AddListener(() => Show(View.Chip));
            chip.GetComponent<Button>().onClick.AddListener(() => place.Recenter());
            place.Recentered += () =>
            {
                if (view == View.Chip) Show(View.Recording);
            };
            place.LeftView += () =>
            {
                // While recording, a panel left behind shrinks to the chip, which stays in view. Otherwise it comes back in
                // front.
                if (isRecording) Show(View.Chip);
                else place.Recenter();
            };
            Show(View.Ready);
            ShowCard(false);
            card.Clear();
            Say("", false);
            ShowLastRecording(null, null, default);
            ShowStreams("Streams", Array.Empty<string>());
        }

        void Update()
        {
            if (discardAsked && Time.realtimeSinceStartupAsDouble - discardAskedAt > DiscardSeconds) AskDiscard(false);
        }

        void PressDiscard()
        {
            if (!discardAsked)
            {
                AskDiscard(true);
                return;
            }
            AskDiscard(false);
            DiscardPressed?.Invoke();
        }

        void AskDiscard(bool on)
        {
            discardAsked = on;
            discardAskedAt = Time.realtimeSinceStartupAsDouble;
            discardText.text = on ? "Press again to delete" : "Discard";
        }

        void Show(View next)
        {
            view = next;
            ready.SetActive(next == View.Ready);
            recording.SetActive(next == View.Recording);
            details.SetActive(next == View.Details);
            chip.SetActive(next == View.Chip);
            frame.SetActive(next != View.Chip);
            // The open recording view already has a red REC sign.
            if (recordSign != null) recordSign.gameObject.SetActive(next != View.Recording);
            // The chip is pinned to the view, as the recording's sign. Opened, the panel stays where it is in the room, so
            // that the rays can reach its buttons.
            place.Pin(next == View.Chip);
        }

        /// <summary>The performance card, for RecorderSample to fill while it is shown.</summary>
        public PerformanceCard Card => card;

        public bool CardShown => card.gameObject.activeSelf;

        void ShowCard(bool on)
        {
            card.gameObject.SetActive(on);
            foreach (Text text in cardToggleTexts) text.text = on ? "Hide performance" : "Show performance";
        }

        /// <summary>The presets and config assets to choose from, as rows; choosing one raises PresetChosen.</summary>
        public void ShowPresets(IReadOnlyList<string> names)
        {
            for (int i = 0; i < names.Count; ++i)
            {
                RectTransform row = Instantiate(presetRow, presetRow.parent);
                row.name = names[i];
                row.gameObject.SetActive(true);
                int index = i;
                var button = row.GetComponent<Button>();
                button.onClick.AddListener(() => PresetChosen?.Invoke(index));
                var name = row.Find("Name").GetComponent<Text>();
                name.text = names[i];
                presets.Add((button, name, row.Find("Description").GetComponent<Text>(), row.Find("Outline").gameObject));
            }
        }

        /// <summary>
        /// The chosen row, with what it records, its rate and the rest of its facts. warnings are amber; a choice that
        /// cannot be recorded has no rate.
        /// </summary>
        public void ShowChoice(int chosen, string summary, string rate, string otherFacts, string warning)
        {
            for (int i = 0; i < presets.Count; ++i)
            {
                bool on = i == chosen;
                presets[i].name.color = on ? Palette.Full : Palette.Half;
                presets[i].outline.SetActive(on);
                presets[i].description.gameObject.SetActive(on);
                if (on) presets[i].description.text = summary;
            }
            facts.gameObject.SetActive(rate != null);
            if (rate != null) facts.text = $"<color=#{ColorUtility.ToHtmlStringRGB(Palette.Full)}>{rate}</color>, {otherFacts}";
            warnings.gameObject.SetActive(!string.IsNullOrEmpty(warning));
            warnings.text = warning;
        }

        /// <summary>The sign beside the name: READY, or what the recorder is busy with (ASKING, STARTING, SAVING, DELETING).</summary>
        public void ShowSign(string word) => sign.text = word;

        /// <summary>Shows camera use independently of recording, including on the pinned chip.</summary>
        public void ShowLiveCamera(LiveCameraState state)
        {
            if (shownCamera == state) return;
            shownCamera = state;
            if (liveSign == null)
            {
                var row = new GameObject("Camera use", typeof(RectTransform), typeof(HorizontalLayoutGroup));
                row.transform.SetParent(ready.transform.parent, false);
                row.transform.SetSiblingIndex(ready.transform.GetSiblingIndex());
                var layout = row.GetComponent<HorizontalLayoutGroup>();
                layout.childControlWidth = layout.childControlHeight = true;
                layout.childForceExpandWidth = layout.childForceExpandHeight = false;
                layout.childAlignment = TextAnchor.MiddleCenter;
                layout.padding = new RectOffset(10, 10, 6, 4);
                layout.spacing = 16;
                liveSign = Instantiate(sign, row.transform);
                recordSign = Instantiate(sign, row.transform);
                recordSign.text = "REC";
                recordSign.color = isRecording ? Palette.Red : Palette.Unlit;
                recordSign.gameObject.SetActive(view != View.Recording);
            }
            liveSign.text = state == LiveCameraState.Failed ? "LIVE CAM FAILED" : "LIVE CAM";
            liveSign.color = state == LiveCameraState.Failed ? Palette.Amber
                : state == LiveCameraState.Starting || state == LiveCameraState.Running ? Palette.Green : Palette.Unlit;
        }

        /// <summary>The consent and protocol a recording will carry, under the facts of the chosen configuration.</summary>
        public void ShowConsent(string text) => readyConsent.text = text;

        /// <summary>A message under the controls: what happened last, amber for a problem. Empty for none.</summary>
        public void Say(string message, bool problem)
        {
            Say(readyMessage, message, problem);
            Say(recordingMessage, message, problem);
        }

        static void Say(Text text, string message, bool problem)
        {
            text.gameObject.SetActive(!string.IsNullOrEmpty(message));
            text.text = message;
            text.color = problem ? Palette.Amber : Palette.Half;
        }

        public void Enable(bool choose, bool canStart, bool canStop, bool canDiscard)
        {
            foreach (var preset in presets) SetInteractable(preset.button, choose);
            SetInteractable(record, canStart);
            SetInteractable(stop, canStop);
            SetInteractable(chipStop, canStop);
            SetInteractable(readyDiscard, canDiscard);
            if (!canDiscard && discardAsked) AskDiscard(false);
        }

        // A control that cannot be used is dimmed as a whole, its text and outline too.
        static void SetInteractable(Selectable control, bool on)
        {
            if (control.interactable == on) return;
            control.interactable = on;
            control.GetComponent<CanvasGroup>().alpha = on ? 1 : 0.3f;
        }

        /// <summary>
        /// Once a frame: shrinks the panel to the chip when a recording starts, opens it in front of the wearer when one
        /// ends, and shows the time.
        /// </summary>
        public void ShowRecording(bool on, double seconds)
        {
            if (on != isRecording)
            {
                isRecording = on;
                if (recordSign != null) recordSign.color = on ? Palette.Red : Palette.Unlit;
                // Nothing is known to be wrong with a new recording until RecorderSample looks.
                chipWord.gameObject.SetActive(false);
                Show(on ? View.Chip : View.Ready);
                if (!on) place.Recenter();
            }
            if (!on) return;
            foreach (ClockFace clock in clocks) clock.Show(seconds);
        }

        /// <summary>
        /// The recording's problems, worst first, and how many streams have none: on the chip, how many problems in the
        /// worst one's colour, and nothing when there are none; open, a row for each, as many as fit.
        /// </summary>
        public void ShowHealth(IReadOnlyList<Problem> found, int ok, int starting, string sizeAndPresetText)
        {
            sizeAndPreset.text = sizeAndPresetText;
            for (int i = 0; i < problems.Length; ++i)
            {
                bool shown = i < found.Count;
                problemRows[i].gameObject.SetActive(shown);
                if (!shown) continue;
                problems[i].lamp.color = Palette.Of(found[i].Lamp);
                problems[i].text.color = Palette.Of(found[i].Lamp);
                problems[i].text.text = found[i].Text;
            }
            okText.text = Problems.Summary(ok, starting, found.Count > 0);
            okLamp.color = ok > 0 ? Palette.Green : Palette.Half;
            // With nothing wrong, the chip is only the red dot and the time.
            chipWord.gameObject.SetActive(found.Count > 0);
            if (found.Count == 0) return;
            // The word takes the worst problem's colour, to be read from the corner of the eye. It has no lamp: a second
            // dot beside the red one would read as part of the recording's sign.
            chipWord.color = Palette.Of(found[0].Lamp);
            chipWord.text = found.Count == 1 ? "1 problem" : found.Count + " problems";
        }

        /// <summary>
        /// The last recording, under the Record button: what was saved, the folder it is in, and how it went, its text in
        /// its lamp's colour unless all went well; with Discard under it. saved is null for none.
        /// </summary>
        public void ShowLastRecording(string saved, string folder, Problem verdict)
        {
            if (discardAsked) AskDiscard(false);
            last.SetActive(saved != null);
            readyDiscard.gameObject.SetActive(saved != null);
            if (saved == null) return;
            lastRecording.text = saved;
            lastFolder.text = folder;
            verdictLamp.color = Palette.Of(verdict.Lamp);
            verdictText.color = verdict.Lamp == Lamp.Green ? Palette.Half : Palette.Of(verdict.Lamp);
            verdictText.text = verdict.Text;
        }

        /// <summary>
        /// A row in Details for each stream, under a title: the recording's streams, or those a configuration would record.
        /// </summary>
        public void ShowStreams(string title, IReadOnlyList<string> labels)
        {
            detailsTitle.text = title;
            foreach (GameObject row in streamRows) Destroy(row);
            streamRows.Clear();
            streams.Clear();
            for (int i = 0; i < labels.Count; ++i)
            {
                RectTransform row = Instantiate(streamRow, streamRow.parent);
                row.gameObject.SetActive(true);
                row.Find("Label").GetComponent<Text>().text = labels[i];
                streamRows.Add(row.gameObject);
                streams.Add((row.Find("Lamp").GetComponent<Image>(), row.Find("Detail").GetComponent<Text>()));
                ShowStream(i, Lamp.Waiting, "");
            }
            // As tall as its rows, up to rowsShown of them, and from the top: the list is anchored at the top of its view.
            float gap = streamList.content.GetComponent<VerticalLayoutGroup>().spacing;
            float pitch = streamRow.GetComponent<LayoutElement>().preferredHeight + gap;
            streamList.GetComponent<LayoutElement>().preferredHeight = Mathf.Max(0, Math.Min(labels.Count, rowsShown) * pitch - gap);
            streamList.content.anchoredPosition = Vector2.zero;
            noStreams.SetActive(labels.Count == 0);
            // A configuration that cannot be recorded has nothing to list.
            readyDetails.gameObject.SetActive(labels.Count > 0);
        }

        public void ShowStream(int stream, Lamp lamp, string detail)
        {
            streams[stream].lamp.color = Palette.Of(lamp);
            streams[stream].detail.text = detail;
        }

        public void ShowWriter(Lamp lamp, string text)
        {
            writerLamp.color = Palette.Of(lamp);
            writer.text = text;
        }

        /// <summary>Consent, protocol and folder, at the foot of Details.</summary>
        public void ShowSession(string text) => session.text = text;
    }
}
