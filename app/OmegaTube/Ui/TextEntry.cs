using System;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;
using static OmegaTube.I18n;

namespace OmegaTube.Ui
{
    // Full-screen text input over the current screen (the player keeps playing under it): the on-screen keyboard
    // (OnScreenKeyboard.cs), a growing text box, and Cancel / Send keys. The owner forwards keys to Key() and
    // removes the view when Done is called.
    public class TextEntry : View
    {
        private enum KeyAction { Space, Delete, Cancel, Send }
        private const int KeyW = 104, KeyH = 76, KeyGap = 10;
        private const int PanelW = 1240, BoxW = PanelW - 120, BoxLines = 5;
        private static float BoxSize => Theme.BodySize + 4;

        // (text) on Send, null on Cancel / Back.
        public Action<string> Done;

        private readonly TextLabel box;
        private readonly TextLabel counter;
        private readonly OnScreenKeyboard keyboard;
        private readonly string placeholder;
        private readonly int maxLength;
        private readonly string sendLabel;   // the confirm key ("Send" by default)
        private string text;
        private bool busy;

        public string Text => text;

        // sendLabel: the confirm key's text (null: "Send").
        public TextEntry(string title, string placeholder, string initial, int maxLength, string sendLabel = null)
        {
            this.sendLabel = sendLabel;
            this.placeholder = placeholder;
            this.maxLength = maxLength;
            text = initial ?? "";
            Size = new Size(1920, 1080);
            BackgroundColor = new Color(0, 0, 0, 0.6f);

            int panelH = 110 + (int)(BoxLines * BoxSize * 1.35f) + 70 + 5 * (KeyH + KeyGap) + 40;
            var panel = Widgets.Rounded(new Color(Theme.Panel.R, Theme.Panel.G, Theme.Panel.B, 0.98f), PanelW, panelH, Theme.PanelRadius);
            panel.Position = new Position((1920 - PanelW) / 2, (1080 - panelH) / 2);
            Add(panel);

            var heading = Widgets.Label(title, Theme.TitleSize, Theme.Text, PanelW - 120);
            heading.Position = new Position(60, 36);
            Widgets.Bold(heading);
            panel.Add(heading);

            int boxH = (int)(BoxLines * BoxSize * 1.35f) + 20;
            var frame = Widgets.Rounded(Theme.Surface, BoxW, boxH, 12);
            frame.Position = new Position(60, 100);
            panel.Add(frame);
            box = Widgets.Label("", BoxSize, Theme.Text, BoxW - 40, boxH - 20);
            box.MultiLine = true;
            box.Ellipsis = false;
            box.VerticalAlignment = VerticalAlignment.Top;
            box.Position = new Position(20, 10);
            frame.Add(box);
            counter = Widgets.Label("", Theme.SmallSize, Theme.TextDim, 300);
            counter.HorizontalAlignment = HorizontalAlignment.End;
            counter.Position = new Position(60 + BoxW - 300, 100 + boxH + 6);
            panel.Add(counter);

            // The action keys' labels, in KeyAction's order.
            keyboard = new OnScreenKeyboard(KeyW, KeyH, KeyGap, new Func<string>[]
            {
                () => T("Space"), () => "← " + T("Delete"), () => T("Cancel"),
                () => busy ? T("Sending…") : sendLabel ?? T("Send"),
            }, repeatAction: (int)KeyAction.Delete, litAction: (int)KeyAction.Send, radius: 10f);
            keyboard.Position = new Position((PanelW - (int)keyboard.SizeWidth) / 2, 100 + boxH + 50);
            keyboard.Typed = s =>
            {
                Type(s);
                Refresh();
            };
            keyboard.Pressed = i => Press((KeyAction)i);
            panel.Add(keyboard);
            Refresh();
        }

        // While sending: keys ignored, the Send key says so.
        public void SetBusy(bool value)
        {
            busy = value;
            keyboard.RelabelActions();
        }

        private void Refresh()
        {
            int perLine = Math.Max(10, (int)((BoxW - 40) / (BoxSize * 0.55f)));
            if (text.Length == 0)
            {
                box.Text = placeholder;
                box.TextColor = Theme.TextDim;
            }
            else
            {
                // Last lines only, so the cursor stays in view.
                string[] lines = Widgets.Wrap(text, perLine).Split('\n');
                int from = Math.Max(0, lines.Length - BoxLines);
                box.Text = string.Join("\n", lines, from, lines.Length - from) + "_";
                box.TextColor = Theme.Text;
            }
            counter.Text = text.Length + " / " + maxLength;
        }

        public void Key(string key)
        {
            if (busy)
            {
                return;
            }
            // Moves that leave the keyboard stay on it: there is nothing else to focus. Typed and Pressed refresh the box.
            if (!keyboard.Key(key) && (key == "XF86Back" || key == "Escape"))
            {
                Done?.Invoke(null);
            }
        }

        private void Type(string s)
        {
            if (text.Length + s.Length <= maxLength)
            {
                text += s;
            }
        }

        private void Press(KeyAction action)
        {
            switch (action)
            {
                case KeyAction.Space:
                    if (text.Length > 0 && !text.EndsWith(" "))
                    {
                        Type(" ");
                    }
                    break;
                case KeyAction.Delete:
                    if (text.Length > 0)
                    {
                        text = text.Substring(0, text.Length - 1);
                    }
                    break;
                case KeyAction.Cancel:
                    Done?.Invoke(null);
                    return;
                case KeyAction.Send:
                    if (text.Trim().Length > 0)
                    {
                        Done?.Invoke(text.Trim());
                        return;
                    }
                    break;
            }
            Refresh();
        }

        protected override void Dispose(DisposeTypes type)
        {
            if (type == DisposeTypes.Explicit)
            {
                keyboard.Dispose();   // it may still be waiting for OK to come up (App.KeyReleased)
            }
            base.Dispose(type);
        }
    }
}
