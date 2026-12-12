using UnityEngine;
using UnityEngine.EventSystems;
using UnityEngine.InputSystem;
using UnityEngine.UI;

namespace Ml2Rec.Samples
{
    /// <summary>
    /// Points at a world-space panel with a ray, from the controller or from a hand, and presses its buttons with the
    /// trigger or a pinch; held on a list that scrolls, the trigger or the pinch drags it. A TrackedPoseDriver on the same
    /// object moves it with the controller's pointer pose or the hand's aim pose. The buttons get the pointer events a mouse
    /// gives them, so the panel needs no EventSystem input module. A hand's ray shakes with the tracking and moves as the
    /// fingers close and open, so for a hand the ray is steadied, and holds on to the control it is on within a margin.
    /// </summary>
    public sealed class RayPointer : MonoBehaviour
    {
        // A hand this close to the controller is taken to be holding it.
        const float HoldingM = 0.2f;

        [SerializeField] RectTransform panel;
        [Tooltip("Shows where the ray meets the panel; a child of the panel.")]
        [SerializeField] RectTransform dot;
        [SerializeField] LineRenderer ray;
        [Tooltip("Presses the button pointed at: the controller's trigger, or a hand's pinch.")]
        [SerializeField] InputActionProperty press = ButtonAction("Press", "<MagicLeapController>/trigger");
        [Tooltip("On while the controller or the hand is tracked.")]
        [SerializeField] InputActionProperty tracked = ButtonAction("Tracked", "<MagicLeapController>/isTracked");
        [Tooltip("For a hand: the controller's pointer. The hand has no ray while it holds the controller.")]
        [SerializeField] RayPointer controller;
        [SerializeField] float rayLength = 2;
        [Tooltip("The cutoff at rest, in Hz, of the 1€ filter that steadies the ray; 0 leaves the ray as tracked, as for the controller.")]
        [SerializeField] float steadyHz;
        [Tooltip("How much the filter's cutoff rises, in Hz, per radian a second the ray turns: the higher, the closer it follows a quick move.")]
        [SerializeField] float steadyBeta = 3;
        [Tooltip("How far, in the panel's units, the ray may go off the control it is on and stay on it until it is on another; held, twice as far, and its release still presses it.")]
        [SerializeField] float margin;
        [Tooltip("How far the press must go, 0 to 1, to press: the trigger's pull, or how closed the pinch is (SwingPress).")]
        [SerializeField] float pressAt = 0.5f;
        [Tooltip("How far the press must rise from its lowest to press, and fall from its highest to let go (SwingPress).")]
        [SerializeField] float swing = 0.5f;

        Selectable[] buttons;
        Selectable hovered, pressed;
        PointerEventData pointer;
        ScrollRect[] lists;
        ScrollRect dragged;
        float dragFrom, positionFrom;
        OneEuro steadyOrigin, steadyDirection;
        SwingPress presses;

        /// <summary>True while the ray is drawn: the controller or the hand is tracked, and a hand is not holding the controller.</summary>
        public bool Shown { get; private set; }

        void OnEnable()
        {
            press.action.Enable();
            tracked.action.Enable();
        }

        void OnDisable()
        {
            press.action.Disable();
            tracked.action.Disable();
        }

        void Start()
        {
            buttons = panel.GetComponentsInChildren<Selectable>(true);
            lists = panel.GetComponentsInChildren<ScrollRect>(true);
            pointer = new PointerEventData(EventSystem.current) { button = PointerEventData.InputButton.Left };
            presses = new SwingPress(pressAt, swing);
        }

        void Update()
        {
            if (buttons == null) return;
            Shown = tracked.action.IsPressed() && !Holding();
            Ray aim = Aim();
            bool onPanel = PanelHit.TryHit(aim, panel.worldToLocalMatrix, panel.rect, out Vector2 local, out float distance) && Shown;
            ray.enabled = Shown;
            ray.SetPosition(0, aim.origin);
            ray.SetPosition(1, aim.GetPoint(onPanel ? distance : rayLength));
            dot.gameObject.SetActive(onPanel);
            dot.localPosition = local;

            // Held, the pressed control is the only one the ray can be on, so that its release presses it or nothing.
            if (pressed != null) Hover(Near(aim, pressed, 2 * margin) ? pressed : null);
            else Hover(Shown && dragged == null ? ButtonAt(aim) : null);
            presses.Next(press.action.ReadValue<float>(), out bool pressedNow, out bool releasedNow);
            if (pressedNow && hovered != null)
            {
                pressed = hovered;
                ExecuteEvents.Execute(pressed.gameObject, pointer, ExecuteEvents.pointerDownHandler);
            }
            else if (pressedNow && onPanel)
            {
                dragged = ListAt(aim, out dragFrom);
                if (dragged != null) positionFrom = dragged.verticalNormalizedPosition;
            }
            if (dragged != null)
            {
                if (presses.Down && dragged.isActiveAndEnabled) Drag(aim);
                else dragged = null;
            }
            if (releasedNow && pressed != null)
            {
                ExecuteEvents.Execute(pressed.gameObject, pointer, ExecuteEvents.pointerUpHandler);
                if (pressed == hovered) ExecuteEvents.Execute(pressed.gameObject, pointer, ExecuteEvents.pointerClickHandler);
                pressed = null;
            }
        }

        Ray Aim()
        {
            if (steadyHz <= 0 || !Shown)
            {
                steadyOrigin.Reset();
                steadyDirection.Reset();
                return new Ray(transform.position, transform.forward);
            }
            float seconds = Time.unscaledDeltaTime;
            return new Ray(steadyOrigin.Filter(transform.position, seconds, steadyHz, steadyBeta),
                steadyDirection.Filter(transform.forward, seconds, steadyHz, steadyBeta));
        }

        // The hand that holds the controller may be tracked too; its ray would be a second one from the same hand.
        bool Holding() => controller != null && controller.Shown && Vector3.Distance(transform.position, controller.transform.position) < HoldingM;

        // The topmost control under the ray. The buttons are in the hierarchy's order, which is the order they are drawn
        // in, so the last one the ray meets is on top, as the chip's stop button is on the chip.
        Selectable ButtonAt(Ray aim)
        {
            Selectable top = null;
            foreach (Selectable button in buttons)
                if (Near(aim, button, 0)) top = button;
            // A ray that shakes, or dips as a pinch closes, stays on the control it was on until it is on another.
            if (top == null && hovered != null && Near(aim, hovered, margin)) top = hovered;
            return top;
        }

        // Whether the ray is on a usable control, or within margin of it.
        static bool Near(Ray aim, Selectable control, float margin)
        {
            if (!control.isActiveAndEnabled || !control.IsInteractable()) return false;
            var rect = (RectTransform)control.transform;
            Rect area = rect.rect;
            area.min -= new Vector2(margin, margin);
            area.max += new Vector2(margin, margin);
            return PanelHit.TryHit(aim, rect.worldToLocalMatrix, area, out _, out _);
        }

        ScrollRect ListAt(Ray aim, out float y)
        {
            foreach (ScrollRect list in lists)
            {
                var rect = (RectTransform)list.transform;
                if (list.isActiveAndEnabled && PanelHit.TryHit(aim, rect.worldToLocalMatrix, rect.rect, out Vector2 local, out _))
                {
                    y = local.y;
                    return list;
                }
            }
            y = 0;
            return null;
        }

        // The list follows the ray up and down, as if held at the point the ray first met.
        void Drag(Ray aim)
        {
            var rect = (RectTransform)dragged.transform;
            // Off the list, TryHit still gives the point on its plane; distance is 0 only when the ray misses the plane.
            PanelHit.TryHit(aim, rect.worldToLocalMatrix, rect.rect, out Vector2 local, out float distance);
            float scrollable = dragged.content.rect.height - dragged.viewport.rect.height;
            if (distance > 0 && scrollable > 0)
                dragged.verticalNormalizedPosition = Mathf.Clamp01(positionFrom - (local.y - dragFrom) / scrollable);
        }

        void Hover(Selectable button)
        {
            if (button == hovered) return;
            if (hovered != null) ExecuteEvents.Execute(hovered.gameObject, pointer, ExecuteEvents.pointerExitHandler);
            hovered = button;
            if (hovered != null) ExecuteEvents.Execute(hovered.gameObject, pointer, ExecuteEvents.pointerEnterHandler);
        }

        /// <summary>A button action on one binding, as the scene builder gives each pointer.</summary>
        public static InputActionProperty ButtonAction(string name, string binding) => new InputActionProperty(new InputAction(name, InputActionType.Button, binding));
    }
}
