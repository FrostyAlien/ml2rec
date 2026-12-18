---
name: ml2rec recorder sample
description: The recorder sample's in-headset UI on Magic Leap 2, drawn as emitted light on an additive display.
colors:
  full: "#F2F2EE"
  half: "#ADADA9"
  unlit: "#3A3A38"
  tally-red: "#FF3B30"
  amber: "#FFB21E"
  green: "#3BE07A"
typography:
  brand:
    fontFamily: "Barlow Condensed Bold"
    fontSize: "28px"
    fontWeight: 700
  clock:
    fontFamily: "Barlow Condensed SemiBold"
    fontSize: "34px"
    fontWeight: 600
  button-caps:
    fontFamily: "Barlow Condensed Bold"
    fontSize: "19px"
    fontWeight: 700
    letterSpacing: "0.12em"
  record-caps:
    fontFamily: "Barlow Condensed Bold"
    fontSize: "22px"
    fontWeight: 700
    letterSpacing: "0.12em"
  sign-caps:
    fontFamily: "Barlow Condensed Bold"
    fontSize: "16px"
    fontWeight: 700
    letterSpacing: "0.14em"
  title:
    fontFamily: "Barlow Condensed SemiBold"
    fontSize: "19px"
    fontWeight: 600
  problem:
    fontFamily: "Barlow Medium"
    fontSize: "18px"
    fontWeight: 500
  body:
    fontFamily: "Barlow Medium"
    fontSize: "17px"
    fontWeight: 500
  link:
    fontFamily: "Barlow SemiBold"
    fontSize: "17px"
    fontWeight: 600
  figure:
    fontFamily: "Barlow Condensed SemiBold"
    fontSize: "16px"
    fontWeight: 600
  card-name:
    fontFamily: "Barlow Medium"
    fontSize: "15px"
    fontWeight: 500
  small:
    fontFamily: "Barlow Medium"
    fontSize: "16px"
    fontWeight: 500
rounded:
  corner: "5px"
  pill: "27.5px"
spacing:
  card-row: "4px"
  row: "10px"
  group: "12px"
  section: "16px"
components:
  button-record:
    textColor: "{colors.full}"
    typography: "{typography.record-caps}"
    rounded: "{rounded.corner}"
    height: "58px"
  button-stop:
    textColor: "{colors.full}"
    typography: "{typography.button-caps}"
    rounded: "{rounded.corner}"
    height: "48px"
  link:
    textColor: "{colors.full}"
    typography: "{typography.link}"
    padding: "3px 6px"
  preset-row:
    textColor: "{colors.half}"
    typography: "{typography.title}"
    rounded: "{rounded.corner}"
    padding: "9px 14px"
  preset-row-chosen:
    textColor: "{colors.full}"
    typography: "{typography.title}"
    rounded: "{rounded.corner}"
    padding: "9px 14px"
  sign-ready:
    textColor: "{colors.half}"
    typography: "{typography.sign-caps}"
    rounded: "{rounded.corner}"
    padding: "3px 10px"
  sign-rec:
    backgroundColor: "{colors.tally-red}"
    textColor: "#FFFFFF"
    typography: "{typography.sign-caps}"
    rounded: "{rounded.corner}"
    padding: "3px 10px"
  chip:
    textColor: "{colors.full}"
    typography: "{typography.clock}"
    rounded: "{rounded.pill}"
    padding: "0 24px 0 6px"
    height: "56px"
  card:
    rounded: "{rounded.corner}"
    padding: "10px 14px"
    width: "308px"
---

# Design System: ml2rec recorder sample

## Overview

**Creative North Star: "The Tally Light"**

The recorder sample's UI is broadcast studio signage drawn in light: an ON AIR style sign, tally lamps and a studio clock. It is quiet when ready, red when live, and readable from the corner of the eye. Magic Leap 2's display is additive, so black is see-through and any dark plate shows as grey haze. Everything is therefore text, thin outlines and lamps over the room. There are no filled backgrounds.

The UI is a world-space uGUI panel about 1.1 m ahead, driven by a ray from the controller or a hand, plus two smaller pieces pinned to the view: the chip the panel shrinks to while recording, which is the recording's sign at the top left, and a performance card for developers at the top right. While recording, the panel shows only problems; Details holds the full tables.

All sizes here are canvas units, written as px. The canvas scale is 0.000768 m per unit, so 25 units are 1 degree at 1.1 m, and about 22.7 at the card's 1 m. ML2 shows about 32.7 pixels per degree, about 1.3 headset pixels per unit on the panel.

**Key Characteristics:**
- Emitted light only: text and 1.5-unit outlines in two levels of white, plus coloured lamps.
- Colour lives on lamps: green, amber and red say health; red alone says recording.
- Barlow for reading, Barlow Condensed for figures and names, spaced Condensed Bold capitals for signs and button words.
- Figures and changing words sit in slots of fixed width, so nothing moves under the ray.
- One rounded corner (5) for every outline; the chip has round ends.

## Colors

Two levels of white and three lamp colours, on a background that does not exist.

### Primary
- **Tally Red** (tally-red): the REC sign's lit fill, the RECORD button's lamp, the chip's stop button, and red health lamps (a failed stream, a failed write, a full writer backlog, a headset too hot).

### Secondary
- **Amber** (amber): orange health lamps (a stream that is dropping, lost, has not started or is unavailable, a failed sync, a hot headset, low storage), warnings and problem messages, the card's recorder value when it is over budget, the budget line in the card's recorder graph, and its line above the budget.
- **Green** (green): healthy lamps: a running stream, the "other streams OK" line.

### Neutral
- **Full** (full): what is read or acted on: the brand, the chosen preset, button words and outlines of usable controls, links and their underlines, the clock, stream names, card values and graph lines, the pointer dot.
- **Half** (half): context: the panel's and the card's outlines, the READY sign, unchosen presets, facts and messages, stream details, card names, graph baselines, the chip's outline, a stream that is waiting.
- **Unlit** (unlit): a lamp that is off. Nothing else.

### Named Rules
**The Emitted Light Rule.** A filled shape is light. Only lit things are filled: lamps, the red REC sign, the ray's hover light (white at 14%, 28% pressed). No dark, grey or tinted plate behind content, ever.

**The Two Levels Rule.** Text and outlines are Full or Half. Full is what to read or press; Half is context. A control that cannot be used is dimmed as a whole to 30%.

**The Lamp Colour Rule.** Green, amber and red mean health and appear on lamps and on the text of the problem they light. A problem line takes its lamp's colour; the chip's problem count takes the worst problem's colour.

## Typography

**Display Font:** Barlow Condensed (Bold and SemiBold, OFL, shipped with the sample)
**Body Font:** Barlow (Medium and SemiBold)

**Character:** Condensed figures and spaced capitals read like studio signage; plain Barlow Medium carries sentences.

### Hierarchy
- **Brand / view title** (Condensed Bold, 28): "ml2rec" on Ready; on Details, "Streams" for a recording, or "cv_mr records" for what a configuration would record.
- **Clock** (Condensed SemiBold, 34): the running time on the chip and in the recording view.
- **Record caps** (Condensed Bold, 22, tracked 0.12 em): RECORD.
- **Button caps** (Condensed Bold, 19, tracked 0.12 em): STOP.
- **Title** (Condensed SemiBold, 19): preset names, the chip's problem count.
- **Folder** (Condensed SemiBold, 17): the saved recording's folder, whose long name Condensed keeps on one line.
- **Problem** (Barlow Medium, 18): a problem line while recording, wrapping beside its lamp.
- **Body** (Barlow Medium, 17): facts, warnings, messages, stream rows, what was saved and how it went.
- **Link** (Barlow SemiBold, 17): underlined words that act.
- **Sign caps** (Condensed Bold, 16, tracked 0.14 em): READY and the other words of Ready's sign, REC.
- **Small** (Barlow Medium, 16): the consent line on Ready, the session line in Details.
- **Figure** (Condensed SemiBold, 16, at 1 m): values on the performance card.
- **Card name** (Barlow Medium, 15, at 1 m): card names.

Text is drawn at 2 pixels per unit (CanvasScaler dynamicPixelsPerUnit). Sizes are set by angle: text to read is 0.68 degree or more and nothing is below 0.64 degree (16 on the panel, 15 on the card). ML2's docs give no text sizes; Microsoft's guidance for see-through headsets finds 0.6 to 0.8 degree comfortable.

### Named Rules
**The Fixed Slot Rule.** Anything that changes while being read keeps a fixed width: the clock is one cell per character (figures 0.5 em, colons 0.28 em), the chip's time slot is 3.06 em by 1.2 em, card values are 88 wide and card rows 20 high.

**The Spaced Caps Rule.** Capitals are for signs and button words only, always Condensed Bold and tracked. Everything else is sentence case.

## Layout

The panel is a column that grows down from its top edge, 1.1 m ahead and, when brought in front, 0.08 m above the eyes (about 4 degrees up); it shows one view at a time. Ready and Details are 540 wide (about 22 degrees), padded 26 by 22; the recording view is 380 wide, padded 20 by 18. Gaps: 16 between Ready's groups, 12 in the recording view, 10 in Details, 10 between a lamp and its text, 4 between card rows.

Controls come first and changing content after them, so problems coming and going never move a control under the ray; a message sits under RECORD so it does not move RECORD. Rows that end in a link push it right with a spacer.

While recording, the open panel shrinks to the chip with Hide, at the top right of the recording view as Back is in Details, or once its middle has been more than 35 degrees from the middle of the view for 3 s. The chip is the recording's sign, pinned to the view at the top left: PanelPlace makes the panel a child of the head, so it moves with the head as if drawn on the display, its top left corner 0.28 m left, 0.32 m up and 1.1 m out (about 14 degrees left and 16 degrees up), so that it grows to the right when it has problems to show. Pressed, the chip opens the panel in front of the wearer; its stop button, the red dot at its left end, stops the recording, as Stop does. Opened, the panel stays put in the room, upright, so that the rays can reach its buttons, and when a recording ends it opens in front of the wearer. While not recording, a panel out of view for 3 s comes back in front. The sample takes no controller button for this or anything else: the buttons are left to the app it is copied into.

The performance card is a child of the head too, at the top right: its centre 0.142 m right, 0.188 m up and 1 m out, from about 1.5 to 14.5 degrees right and 5.5 to 16 degrees up: above the middle of the view, and about 4 degrees in from the worst field of view as the left eye sees it, since its edges may be blurry and the card's graphs are at its right. Its top is about level with the chip's, and its foot is clear of the panel's top edge when the panel is in front. It is off until turned on with Show performance, at the foot of Ready beside Details, or at the foot of Details. Ready offers Details whenever there are streams to list: the recording's, or, until there is one, those the chosen configuration would record.

### Named Rules
**The Controls First Rule.** In any view whose content changes, the controls sit above it.

**The In View Rule.** What is pinned to the view is all in view without a turn of the head, for every wearer, and clear of the middle of the view. Magic Leap gives ML2's field of view as 45 by 55 degrees, and the worst among wearers with a good fit as 41 by 49 degrees with a 51-degree diagonal, its edges and corners possibly blurry. The chip and the card stay inside that worst field, at least 1.5 degrees in from its sides and corners as each eye sees them (an eye is 32 mm off the middle, so it sees them up to 1.7 degrees further out), taking the diagonal as the largest angle from the middle in any direction.

**The Problems Only Rule.** While recording, list only what is wrong, worst first, up to four rows, then one green line counting the streams that are OK. A problem is what needs the wearer's notice, not what is normal in a recording: a stream is dropping once it has dropped at least 1% of its samples in about the last minute and at least 5 of them, not when it drops one now and then; a stream still waiting 10 s after the start has not started; the writer is a problem once it is full and video is dropped, not while it is behind; the headset is hot from Android's severe thermal status; a stream left out at the start because its permission is missing (unavailable) is one too, and its line says to declare and grant the permission. Where what comes next is known, the line says so: a lost stream may come back, a failed one stays off, and the recorder stops itself before the storage runs out. The full status belongs to Details. With nothing wrong, the chip is only its stop button and the time.

## Elevation & Depth

Flat. There are no shadows, glows, gradients or translucent plates; depth comes only from where things sit in the room (the panel ahead, the chip and the card pinned to the view). Each ray, the controller's and each hand's, fades from white at 80% to 10% along its length.

### Named Rules
**The No Haze Rule.** Nothing is drawn to darken or separate content, because the display cannot darken: a dark plate becomes grey fog over the room.

## Shapes

Every outline is a 1.5-unit line with a 5-unit corner radius, 9-sliced from one picture (Frame), with a matching fill (Fill) for the REC sign and the hover light. The chip is a pill 56 high with round ends. Lamps are flat discs: 16 on RECORD, 12 beside problem lines, 10 in stream rows; the chip's stop button is a red disc 30 across with a white square 10 across in it. All pictures are white shapes tinted by their Image, drawn by the scene builder at 4 pixels per unit so their edges stay smooth when mipmapped.

## Components

### Buttons
- **Shape:** an outlined rectangle (corner radius 5), no fill at rest.
- **RECORD:** full width, 58 high; a red lamp and the word in Full; outline Full.
- **STOP:** 48 high, stretching to the Details link beside it, with a Full outline. The recording view has no Discard: deleting waits until the recording is saved, and sits away from Stop.
- **Hover / Press:** a white light fills the control at 14% while the ray is on it, 28% when pressed, fading in 0.08 s.
- **Disabled:** the whole control, word and outline, at 30%.

### Links
- **Style:** a Barlow SemiBold word in Full with a 1-unit Full underline, padded 6 by 3: Details, Back, Hide, Discard, Show/Hide performance. Same hover light as buttons.
- **Discard:** it deletes the saved recording, and nothing brings it back, so its first press only turns its word to "Press again to delete" for 3 s; a second press in that time deletes.

### Signs
- **READY:** Half sign caps in a Half outline, padded 10 by 3, beside the brand. While the recorder is busy it says with what: ASKING (for permissions), STARTING (the moment the eye tracker takes after its permission), SAVING, DELETING; the controls are dimmed meanwhile.
- **REC:** white sign caps on a lit Tally Red fill, beside the clock in the recording view.

### Rays
- **Style:** a 2 mm line from the controller's pointer pose or a hand's aim pose, white at 80% fading to 10%, ending at the panel with a 10-unit Full dot, or 2 m out. A hand within 0.2 m of the tracked controller, as when it holds it, has no ray. The trigger or a pinch presses the topmost control the ray is on, or, held on a list that scrolls, drags it.
- **A hand's ray:** it shakes with the tracking and moves as the fingers close and open, so it is steadied with a 1€ filter (1.5 Hz at rest, rising 3 Hz per radian a second), and it stays on the control it is on until it is on another or about 1 degree off it (25 units at the panel); held, the control stays pressed within about 2 degrees, and the pinch's release presses it there. The controller's ray is as tracked, and exact.
- **Press:** a press is a rise of the trigger's or the pinch's value to a press point, and it lets go at a fall from its highest (SwingPress): the trigger presses at half its pull, rising 0.5, and lets go 0.5 back; a pinch presses at 0.8, rising 0.2, and lets go 0.2 back. Fixed press and release points miss pinches: on the headset a hand's pinchValue rested anywhere from 0 to about 0.8 between pinches, and reached 0.85 to 1 in a pinch.

### Preset rows
- **Style:** the name in Condensed SemiBold 19, padded 14 by 9. Unchosen: Half name, no outline. Chosen: Full name, Full outline, and its one-line summary in Half below.
- **Facts:** under the rows, the chosen configuration's rate in Full, then in Half what it comes to an hour, the free storage and how long it lasts at that rate, and the permissions it asks for. 4 below, in Small Half, the consent and protocol the recording will carry. Free storage under the low-storage marks (512 MB, or 15 minutes at the rate) moves to the amber warnings as "Only 400 MB free, 2 min at this rate."

### Problem lines
- **Style:** a 12-unit lamp, as tall as the first line and level with it, then wrapping text in the lamp's colour.

### Last recording
- **Style:** under RECORD once a recording is saved, 4 apart: "Saved 12 min 4 s, about 4.2 GB" in Half; the folder's name in Full; and how it went, a problem line with its lamp. All well, the lamp is green and the text Half: "19 streams OK, none dropped", or how many samples were dropped in all. Otherwise the worst problem in its lamp's colour, with how many more streams had problems: red for a file not written to its end or a failed stream, orange for a stream that dropped more than now and then over the whole recording (the Problems Only Rule's measure) or one that was not recorded for a missing permission. Discard and Details sit at the foot below.

### Stream rows (Details)
- **Style:** a 10-unit lamp, the stream name in Full (210 wide), its rate and counts in Half, in a row 21 high, with the word for a stream that is dropping, lost, failed or unavailable ("not recorded here"), so that the lamp's colour is not the only sign. The file writer gets the same row below the streams.
- **Before a recording:** the chosen configuration's streams with their lamps unlit, each saying why it is there: "asked for", "in every recording", or "added for" the stream or output that needs it, as the resolver added it.
- **Scrolling:** the list is as tall as its rows, up to 12, so that Details stays about as tall as Ready; with more, it scrolls. Held on the list, the trigger or a pinch drags it: the list follows the ray up and down. A bar at its right shows where the list is, a 1.5-unit Half line with the part in view as a 3-unit Full bar, and only while the list scrolls.

### Chip
- **Style:** a Half pill outline, padded 6 at the left and 24 at the right, around the stop button and the time. With nothing wrong, that is all. With problems, the problem count follows in the worst problem's colour, with no lamp, so that the stop button is the chip's only dot; the chip grows to the right.
- **Press:** the chip is a control: the hover light fills the pill while a ray is on it, and a press opens the panel.
- **Stop:** the stop button is a control of its own, on top of the chip and round with the pill's left end: a red disc 30 across with a white square, in a hover light 44 across. A press stops the recording at once, as STOP does; the panel then opens in front with the saved recording.

### Performance card
- **Style:** 308 wide, a Half outline, padded 14 by 10. Each row: a Half name (15, 96 wide), a Full value (Condensed 16, 88 wide), and a graph or bar filling the rest, about 80 wide. Rows: frame rate, CPU main (the main thread's mean time a frame), recorder (the worst WriteFrame), writing, writer behind, drops in the last minute, C# heap, storage, battery. There is no GPU row: Unity's FrameTiming has no GPU time on ML2. Before a recording, only the frame rate, CPU and heap rows have values; the rest show a dash.
- **Graphs:** a 2-unit Full line through the values, newest on the right, on a 1-unit Half baseline, with a solid 1-unit line across at a mark. Lines, not bars: bars as narrow as these graphs need are too thin and dense to read on ML2's display. The frame rate and CPU graphs scale to their highest value. The recorder graph has a fixed scale of twice the 0.5 ms budget, with an amber line at the budget and the line amber above it; the writing graph marks the registry's estimate in Half.
- **Writer bar:** a Half outlined track 10 high with the backlog as a bar inside, Half, or amber or red with the writer's lamp.

## Do's and Don'ts

### Do:
- **Do** draw with Full and Half only, and fill only what is lit.
- **Do** give every outline the same 1.5-unit line and 5-unit corner.
- **Do** put any figure that changes in a slot of fixed width.
- **Do** keep controls above content that comes and goes.
- **Do** colour a problem's text with its lamp.
- **Do** size text by angle: 0.68 degree or more for what is read, never below 0.64 degree.

### Don't:
- **Don't** put a dark, grey or tinted plate behind any content; it shows as haze.
- **Don't** add shadows, glows or gradients to lamps, signs or outlines.
- **Don't** use green, amber or red for anything but health, or red for anything but health and recording.
- **Don't** set sentences or labels in capitals; capitals are for signs and button words.
- **Don't** list healthy streams while recording.
- **Don't** let anything trail or drift after the head: what belongs to the view is pinned to it, and what belongs to the room stays put.
- **Don't** show a figure the headset does not measure; say that it is not measured.
