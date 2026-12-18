using System;
using System.Collections.Generic;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;

namespace OmegaTube.Ui
{
    // The on-screen keyboard of the search screen and the text entry: four rows in the user's layout (KeyLayouts.cs),
    // each centred, so a shorter row sits between the keys of the one above as on a phone keyboard, then the action
    // row: the symbols page key, the layout switch key (with two layouts) and the host's action keys.
    // Holding OK on a key opens its variants (é è ê… on e, ! on 1); a small one in the key's corner says which keys
    // have some. Holding OK on Delete keeps deleting. The remote's number keys type digits.
    // The host forwards remote keys to Key() and moves its own focus when Key() returns false.
    public class OnScreenKeyboard : View
    {
        public Action<string> Typed;   // a character to add
        public Action<int> Pressed;    // an action key, by its index in the host's actions

        private const int CharRows = 4, ActionRow = 4;
        private const uint HoldMs = 450, RepeatMs = 100;   // a tap of OK lasts 60 to 120 ms

        private readonly int width, keyW, keyH, gap;
        private readonly float radius;
        private readonly Func<string>[] actions;
        private readonly int repeatAction, litAction;
        private readonly List<List<TextLabel>> keys = new List<List<TextLabel>>();
        private readonly List<List<TextLabel>> corners = new List<List<TextLabel>>();   // first variant, per letter key
        private readonly View popup;
        private readonly List<TextLabel> popupKeys = new List<TextLabel>();
        private readonly int[][] centres = new int[ActionRow + 1][];   // x of the middle of each shown key, per row
        private KeyLayouts.Layout layout, next;   // as drawn: typing follows them, not KeyLayouts.Current
        private int ownKeys;          // the page key, and the layout key with two layouts, before the host's
        private int letterW;          // as drawn: narrower in layouts with more than ten keys in a row
        private int row = 1, col;
        private int wantedX = -1;     // the column kept while moving up and down through rows of other lengths
        private int drawnRow = -1, drawnCol;   // the key painted with the focus
        private bool symbols;
        private bool focused = true;
        private string[] variants;    // shown in the popup, the held key first; null when closed
        private int variantIndex;
        private Timer holdTimer;      // while OK is down on a key that does something when held
        private string held;          // its letter (null on Delete), typed when OK comes up unless the variants opened

        private KeyLayouts.Layout Keys => symbols ? KeyLayouts.Symbols : layout;

        // Another keyboard or Settings changed the layouts since these keys were drawn.
        private bool Stale => layout != KeyLayouts.Current || next != KeyLayouts.Next;

        // keyW: a letter key's width; the keyboard is ten of them wide (longer rows get narrower keys). actions: labels of
        // the host's action keys, in order. repeatAction: the one OK repeats when held (Delete). litAction: the confirm key.
        public OnScreenKeyboard(int keyW, int keyH, int gap, Func<string>[] actions, int repeatAction, int litAction = -1,
                                float radius = 0f)
        {
            width = 10 * (keyW + gap) - gap;
            this.keyW = keyW;
            this.keyH = keyH;
            this.gap = gap;
            this.actions = actions;
            this.repeatAction = repeatAction;
            this.litAction = litAction;
            this.radius = radius;
            Size = new Size(width, (ActionRow + 1) * (keyH + gap) - gap);

            for (int r = 0; r <= ActionRow; r++)
            {
                var line = new List<TextLabel>();
                var lineCorners = new List<TextLabel>();
                // Created for the widest case; Relabel sizes, places and hides them for the current layout.
                int count = r == ActionRow ? actions.Length + 2 : KeyLayouts.MaxColumns;
                for (int c = 0; c < count; c++)
                {
                    TextLabel key = NewKey(r == ActionRow ? Theme.BodySize : Theme.BodySize + 4);
                    if (r < ActionRow)
                    {
                        var corner = Widgets.Label("", Theme.SmallSize - 4, Theme.TextDim, 24, 26);
                        corner.HorizontalAlignment = HorizontalAlignment.Center;
                        corner.PositionY = 2;
                        key.Add(corner);
                        lineCorners.Add(corner);
                    }
                    Add(key);
                    line.Add(key);
                }
                keys.Add(line);
                corners.Add(lineCorners);
            }

            popup = new View();
            for (int i = 0; i <= KeyLayouts.MaxVariants; i++)
            {
                TextLabel key = NewKey(Theme.BodySize + 4);
                popup.Add(key);
                popupKeys.Add(key);
            }
            popup.Hide();
            Add(popup);
            Relabel();
        }

        private TextLabel NewKey(float size)
        {
            var key = Widgets.Label("", size, Theme.Text, 10, keyH);
            key.HorizontalAlignment = HorizontalAlignment.Center;
            key.VerticalAlignment = VerticalAlignment.Center;
            return key;
        }

        // Shows the focus (the host's may be elsewhere). Losing it also closes the variants.
        public bool Focused
        {
            get => focused;
            set
            {
                focused = value;
                if (!focused)
                {
                    CloseVariants();
                }
                if (Stale)
                {
                    Relabel();
                }
                else
                {
                    Paint();
                }
            }
        }

        // Puts the focus on the action row (coming back from below the keyboard).
        public void FocusActionRow()
        {
            CloseVariants();
            row = ActionRow;
            col = Nearest(ActionRow, wantedX >= 0 ? wantedX : centres[ActionRow][0]);
            Paint();
        }

        // Texts, sizes and positions of every key, for the current layout and page.
        public void Relabel()
        {
            CloseVariants();
            layout = KeyLayouts.Current;
            next = KeyLayouts.Next;
            KeyLayouts.Layout shown = Keys;
            letterW = (width - (shown.Widest - 1) * gap) / shown.Widest;
            for (int r = 0; r < CharRows; r++)
            {
                string[] line = shown.Rows[r];
                int x = (width - (line.Length * (letterW + gap) - gap)) / 2;
                centres[r] = new int[line.Length];
                for (int c = 0; c < keys[r].Count; c++)
                {
                    if (c >= line.Length)
                    {
                        keys[r][c].Hide();
                        continue;
                    }
                    string[] v = shown.Variants(line[c]);
                    keys[r][c].Text = line[c];
                    corners[r][c].Text = v.Length > 0 ? v[0] : "";
                    corners[r][c].PositionX = letterW - 26;
                    Place(r, c, x + c * (letterW + gap), letterW);
                }
            }

            // The page and layout keys are a letter key wide, the host's keys share the rest.
            ownKeys = next != layout ? 2 : 1;
            int actionW = (width - ownKeys * (keyW + gap) - (actions.Length - 1) * gap) / actions.Length;
            centres[ActionRow] = new int[ownKeys + actions.Length];
            int ax = 0;
            for (int c = 0; c < keys[ActionRow].Count; c++)
            {
                if (c >= centres[ActionRow].Length)
                {
                    keys[ActionRow][c].Hide();
                    continue;
                }
                int w = c < ownKeys ? keyW : actionW;
                Place(ActionRow, c, ax, w);
                ax += w + gap;
            }
            RelabelActions();
            col = Math.Min(col, centres[row].Length - 1);
            drawnRow = -1;
            Paint();
        }

        // New texts of the action keys (Send saying "Sending…" for a while).
        public void RelabelActions()
        {
            List<TextLabel> line = keys[ActionRow];
            line[0].Text = symbols ? layout.Letters : "!?#";
            if (ownKeys == 2)
            {
                line[1].Text = next.Short;   // names where it leads
            }
            for (int i = 0; i < actions.Length; i++)
            {
                line[ownKeys + i].Text = actions[i]();
            }
        }

        private void Place(int r, int c, int x, int w)
        {
            TextLabel key = keys[r][c];
            key.Size = new Size(w, keyH);
            key.Position = new Position(x, r * (keyH + gap));
            key.Show();
            centres[r][c] = x + w / 2;
            PaintKey(r, c, false);
        }

        // Only the keys whose look changes: the one that had the focus, the one that has it, the popup's.
        private void Paint()
        {
            bool onKeys = focused && variants == null;
            if (drawnRow >= 0 && (!onKeys || drawnRow != row || drawnCol != col))
            {
                PaintKey(drawnRow, drawnCol, false);
                drawnRow = -1;
            }
            if (onKeys && drawnRow < 0)
            {
                PaintKey(row, col, true);
                drawnRow = row;
                drawnCol = col;
            }
            if (variants != null)
            {
                for (int i = 0; i < variants.Length; i++)
                {
                    Widgets.FillRounded(popupKeys[i], i == variantIndex ? Theme.Accent : Theme.Surface, radius);
                }
            }
        }

        private void PaintKey(int r, int c, bool focus)
        {
            bool lit = r == ActionRow && litAction >= 0 && c - ownKeys == litAction;
            Widgets.FillRounded(keys[r][c], focus ? Theme.Accent : lit ? Theme.SurfaceHigh : Theme.Surface, radius);
            if (r < ActionRow)
            {
                corners[r][c].TextColor = focus ? Theme.Text : Theme.TextDim;
            }
        }

        // Returns false for the keys it does not use and for moves that leave the keyboard.
        public bool Key(string key)
        {
            if (Stale)
            {
                Relabel();
            }
            if (holdTimer != null)
            {
                if (key == "Return")
                {
                    return true;
                }
                if (key == "XF86Back" || key == "Escape")
                {
                    CloseVariants();   // Back only cancels the hold: it must not close a reply being typed
                    Paint();
                    return true;
                }
                // Another key while OK is still down: a letter was a tap, unless its variants are open.
                string letter = variants == null ? held : null;
                StopHolding();
                if (letter != null)
                {
                    Typed?.Invoke(letter);
                }
            }
            bool digit = key.Length == 1 && char.IsDigit(key[0]);
            if (variants != null)
            {
                if (!digit)
                {
                    return VariantKey(key);
                }
                CloseVariants();
                Paint();
            }
            switch (key)
            {
                case "Up":
                    if (row == 0)
                    {
                        return false;
                    }
                    MoveToRow(row - 1);
                    break;
                case "Down":
                    if (row == ActionRow)
                    {
                        return false;
                    }
                    MoveToRow(row + 1);
                    break;
                case "Left":
                    if (col == 0)
                    {
                        return false;
                    }
                    col--;
                    wantedX = centres[row][col];
                    break;
                case "Right":
                    if (col == centres[row].Length - 1)
                    {
                        return false;
                    }
                    col++;
                    wantedX = centres[row][col];
                    break;
                case "Return":
                    Press();
                    return true;
                default:
                    if (digit)
                    {
                        Typed?.Invoke(key);   // the remote's number keys
                    }
                    return digit;
            }
            Paint();
            return true;
        }

        private void MoveToRow(int r)
        {
            if (wantedX < 0)
            {
                wantedX = centres[row][col];
            }
            row = r;
            col = Nearest(r, wantedX);
        }

        // The key of row r whose middle is closest to x.
        private int Nearest(int r, int x)
        {
            int best = 0;
            for (int c = 1; c < centres[r].Length; c++)
            {
                if (Math.Abs(centres[r][c] - x) < Math.Abs(centres[r][best] - x))
                {
                    best = c;
                }
            }
            return best;
        }

        // OK on the focused key. The callbacks come last: the host may close itself in Pressed.
        private void Press()
        {
            if (row < ActionRow)
            {
                string s = Keys.Rows[row][col];
                if (Keys.Variants(s).Length > 0)
                {
                    Hold(s);
                }
                else
                {
                    Typed?.Invoke(s);
                }
                return;
            }
            int action = col - ownKeys;
            if (action >= 0)
            {
                if (action == repeatAction)
                {
                    Hold(null);
                }
                Pressed?.Invoke(action);
                return;
            }
            if (col == 0)
            {
                symbols = !symbols;
            }
            else
            {
                symbols = false;
                KeyLayouts.Switch();
            }
            Relabel();
        }

        // ---- holding OK ----
        // OK sends one press and one release however long it is held, and only presses reach the screens:
        // App.KeyReleased says when it comes up and how long it was down.

        private void Hold(string letter)
        {
            held = letter;
            App.KeyReleased += OnReleased;
            holdTimer = new Timer(HoldMs);
            holdTimer.Tick += (s, e) => UiGuard.Tick("OnScreenKeyboard.hold", OnHeld);
            holdTimer.Start();
        }

        private bool OnHeld()
        {
            if (held != null)
            {
                OpenVariants(held);
                return false;   // the release may still tell it was a tap
            }
            holdTimer.Interval = RepeatMs;
            Pressed?.Invoke(repeatAction);
            return true;
        }

        private void OnReleased(string key, uint heldMs)
        {
            if (key != "Return")
            {
                return;
            }
            string letter = held;
            StopHolding();
            if (letter == null)
            {
                return;
            }
            // Timed from the key events, so a busy UI thread running the timer late or early changes nothing
            // (0: the events carry no time).
            bool tap = heldMs > 0 ? heldMs < HoldMs : variants == null;
            if (!tap)
            {
                if (variants == null)
                {
                    OpenVariants(letter);
                }
                return;
            }
            CloseVariants();
            Paint();
            Typed?.Invoke(letter);
        }

        private void StopHolding()
        {
            if (holdTimer == null)
            {
                return;
            }
            App.KeyReleased -= OnReleased;
            holdTimer.Stop();
            holdTimer.Dispose();
            holdTimer = null;
            held = null;
        }

        protected override void Dispose(DisposeTypes type)
        {
            if (type == DisposeTypes.Explicit)
            {
                StopHolding();   // the static event would keep calling a disposed keyboard
            }
            base.Dispose(type);
        }

        // ---- variants ----

        private void OpenVariants(string letter)
        {
            string[] more = Keys.Variants(letter);
            variants = new string[more.Length + 1];
            variants[0] = letter;
            more.CopyTo(variants, 1);
            variantIndex = 1;   // the first variant: the letter itself is there to type it after all

            // Keys as wide as the held one, narrower when they would not fit in the keyboard.
            int w = Math.Min(letterW, (width - gap) / variants.Length - gap);
            int pw = variants.Length * (w + gap) + gap;
            int px = Math.Max(0, Math.Min(width - pw, centres[row][col] - pw / 2));
            // Over the row above, or under the digits row, which has none.
            int py = row > 0 ? row * (keyH + gap) - keyH - gap : keyH - gap;
            popup.Size = new Size(pw, keyH + 2 * gap);
            popup.Position = new Position(px, py);
            Widgets.FillRounded(popup, Theme.SurfaceHigh, radius + gap / 2f);
            for (int i = 0; i < popupKeys.Count; i++)
            {
                TextLabel k = popupKeys[i];
                if (i >= variants.Length)
                {
                    k.Hide();
                    continue;
                }
                k.Text = variants[i];
                k.Size = new Size(w, keyH);
                k.Position = new Position(gap + i * (w + gap), gap);
                k.Show();
            }
            popup.Show();
            popup.RaiseToTop();
            Paint();
        }

        // Also forgets OK held down.
        private void CloseVariants()
        {
            StopHolding();
            if (variants != null)
            {
                variants = null;
                popup.Hide();
            }
        }

        private bool VariantKey(string key)
        {
            switch (key)
            {
                case "Left":
                    variantIndex = Math.Max(0, variantIndex - 1);
                    break;
                case "Right":
                    variantIndex = Math.Min(variants.Length - 1, variantIndex + 1);
                    break;
                case "Return":
                    string s = variants[variantIndex];
                    CloseVariants();
                    Paint();
                    Typed?.Invoke(s);
                    return true;
                default:
                    CloseVariants();   // Up, Down, Back: closed, nothing typed
                    break;
            }
            Paint();
            return true;
        }
    }
}
