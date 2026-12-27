using System;
using System.Collections.Generic;
using OmegaTube.Config;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;

namespace OmegaTube.Ui
{
    // The app's on-screen keyboard (SearchScreen, TextEntry): 8-column key grid on the left (with optional
    // accent popups above keys), a side column on the right (Backspace, &123, language, optional Clear),
    // and a bottom row of wide keys (Space + the owner's keys: Search, or Cancel / Send).
    // The owner forwards arrows to Navigate (false: the move leaves the keyboard) and OK to PressKey.
    public class Keyboard : View
    {
        public enum Result { None, Type, Space, Delete, Clear }
        public enum SideKey { Delete, Symbols, Lang, Clear }

        public sealed class ActionKey
        {
            private string text;
            internal TextLabel LabelView;
            public readonly string Icon;
            public readonly Action OnClick;
            public readonly bool Highlight;

            public string Text
            {
                get => text;
                set
                {
                    text = value;
                    if (LabelView != null && LabelView.HasBody())
                    {
                        LabelView.Text = value;
                    }
                }
            }

            private ActionKey(string text, string icon, Action onClick, bool highlight)
            {
                this.text = text;
                Icon = icon;
                OnClick = onClick;
                Highlight = highlight;
            }

            public static ActionKey FromText(string text, Action onClick = null, bool highlight = false) =>
                new ActionKey(text, null, onClick, highlight);
            public static ActionKey FromIcon(string icon, Action onClick = null, bool highlight = false) =>
                new ActionKey(null, icon, onClick, highlight);
        }

        private const int Cols = KeyboardLayouts.Columns;
        private const int DefaultRows = 4;
        private const int KeyH = 72, Gap = 8, SideGap = Gap * 2;
        private const float KeyRadius = 10f;
        private const int MaxHeight = (DefaultRows + 1) * KeyH + DefaultRows * Gap;
        private static readonly SideKey[] DefaultSideKeys = { SideKey.Delete, SideKey.Symbols, SideKey.Lang, SideKey.Clear };

        private sealed class Cell
        {
            public View Box;
            public TextLabel Label;
            public string Value;
            public bool Dim;
            public Color Bg, Fg;
        }

        private readonly int width, sideW, charsW;
        private readonly ActionKey[] bottomKeys;   // Space, followed by the owner's bottom keys
        private readonly SideKey[] sideKeys;       // right-column buttons, top to bottom
        private readonly List<List<Cell>> keys = new List<List<Cell>>();
        private readonly List<Cell> popupCells = new List<Cell>();
        private KeyboardLayout currentLayout;
        private bool canSwitchLang;
        private View popup;
        private Cell popupAnchor;
        private bool inPopup;
        private int popupCol;
        private int rowH = KeyH;
        private float curCharSize;
        private int row, col, lastCharRow, lastCharCol;
        private bool showSymbols;
        private bool focused = true;

        public bool Focused
        {
            get => focused;
            set
            {
                focused = value;
                Paint();
            }
        }

        private int ActionRow => keys.Count - 1;
        private int SideRows => sideKeys.Length;
        private bool AlignActionToSide => bottomKeys.Length == 2;   // Space under chars, single owner key under side column
        private bool HasSide(int r) => r >= 0 && r < SideRows;
        private bool IsSide(int r, int c) => HasSide(r) && c == keys[r].Count - 1;
        private int CharCount(int r) => HasSide(r) ? keys[r].Count - 1 : keys[r].Count;

        // width: total keyboard width in pixels.
        public Keyboard(int width, ActionKey[] ownKeys = null, SideKey[] sideKeys = null)
        {
            this.width = width;
            sideW = Math.Max(124, width / 6);
            charsW = width - SideGap - sideW;
            int ownCount = ownKeys?.Length ?? 0;
            bottomKeys = new ActionKey[1 + ownCount];
            bottomKeys[0] = ActionKey.FromIcon("space");
            if (ownCount > 0)
            {
                Array.Copy(ownKeys, 0, bottomKeys, 1, ownCount);
            }
            this.sideKeys = sideKeys != null ? (SideKey[])sideKeys.Clone() : DefaultSideKeys;
            Build();
        }

        public void FocusActionRow()
        {
            inPopup = false;
            if (IsSide(row, col))
            {
                col = keys[ActionRow].Count - 1;
            }
            else if (row < ActionRow)
            {
                lastCharCol = col;
                col = BottomColForChar(col);
            }
            row = ActionRow;
            Paint();
        }

        // Rebuilds when the layout or enabled set changed meanwhile (Settings, app language).
        public void Refresh()
        {
            bool canSwitch = KeyboardLayouts.Active.Count > 1;
            if (KeyboardLayouts.Current != currentLayout || canSwitchLang != canSwitch)
            {
                showSymbols = false;
                Build();
            }
        }

        // "Up" / "Down" / "Left" / "Right". False (nothing moved): the move leaves the keyboard.
        public bool Navigate(string direction)
        {
            if (inPopup)
            {
                if (!NavigatePopup(direction))
                {
                    return false;
                }
                Paint();
                return true;
            }
            switch (direction)
            {
                case "Up":
                    if (popup != null)
                    {
                        inPopup = true;
                        popupCol = 0;
                        break;
                    }
                    if (!NavigateVertical(-1))
                    {
                        return false;
                    }
                    break;
                case "Down":
                    if (!NavigateVertical(1))
                    {
                        return false;
                    }
                    break;
                case "Left":
                    if (col == 0)
                    {
                        return false;
                    }
                    col--;
                    break;
                case "Right":
                    if (col == keys[row].Count - 1)
                    {
                        return false;
                    }
                    col++;
                    break;
                default:
                    return false;
            }
            Paint();
            return true;
        }

        private bool NavigatePopup(string direction)
        {
            switch (direction)
            {
                case "Left":
                    if (popupCol > 0)
                    {
                        popupCol--;
                        return true;
                    }
                    if (col == 0)
                    {
                        return false;
                    }
                    inPopup = false;
                    col--;
                    return true;
                case "Right":
                    if (popupCol < popupCells.Count - 1)
                    {
                        popupCol++;
                        return true;
                    }
                    if (col >= keys[row].Count - 1)
                    {
                        return false;
                    }
                    inPopup = false;
                    col++;
                    return true;
                case "Down":
                    inPopup = false;
                    return true;
                case "Up":
                    if (row == 0)
                    {
                        return false;
                    }
                    inPopup = false;
                    row--;
                    col = Math.Min(col, CharCount(row) - 1);
                    return true;
                default:
                    return false;
            }
        }

        private bool NavigateVertical(int dir)
        {
            int to = row + dir;
            if (to < 0 || to > ActionRow)
            {
                return false;
            }
            if (IsSide(row, col))
            {
                if (HasSide(to))
                {
                    row = to;
                    col = keys[to].Count - 1;
                }
                else
                {
                    // Below the last side button leads directly to the right bottom action.
                    row = ActionRow;
                    col = keys[ActionRow].Count - 1;
                }
                return true;
            }
            if (row == ActionRow)
            {
                if (AlignActionToSide && col == keys[ActionRow].Count - 1 && SideRows > 0)
                {
                    row = SideRows - 1;
                    col = keys[row].Count - 1;
                }
                else
                {
                    row = lastCharRow;
                    int chars = CharCount(row);
                    col = chars > 0 ? Math.Min(chars - 1, CharColForBottom(col)) : 0;
                }
                return true;
            }
            if (to > lastCharRow)
            {
                lastCharCol = col;
                row = ActionRow;
                col = BottomColForChar(col);
            }
            else
            {
                row = to;
                col = Math.Min(col, CharCount(row) - 1);
            }
            return true;
        }

        // OK on the focused key. Type: typed holds the character.
        // Side-column toggles (&123, language) and owner ActionKey callbacks are handled here (None).
        public Result PressKey(out string typed)
        {
            typed = null;
            if (inPopup)
            {
                typed = popupCells[popupCol].Value;
                inPopup = false;
                Paint();
                return Result.Type;
            }
            if (row < ActionRow)
            {
                if (IsSide(row, col))
                {
                    switch (sideKeys[row])
                    {
                        case SideKey.Delete:
                            return Result.Delete;
                        case SideKey.Symbols:
                            showSymbols = !showSymbols;
                            Build();
                            return Result.None;
                        case SideKey.Lang:
                            if (KeyboardLayouts.CycleNext())
                            {
                                showSymbols = false;
                                Build();
                            }
                            return Result.None;
                        case SideKey.Clear:
                            return Result.Clear;
                    }
                }
                typed = keys[row][col].Value;
                return Result.Type;
            }
            if (col == 0)
            {
                return Result.Space;
            }
            bottomKeys[col].OnClick?.Invoke();
            return Result.None;
        }

        // Column under the middle of key c in a row of `from` keys, in a row of `to` keys.
        private static int MapColumn(int c, int from, int to) => Math.Min(to - 1, (2 * c + 1) * to / (2 * from));

        // (Re)creates the keys from the flat symbol array; keeps focus on the same side-column button when
        // switching language or symbols.
        private void Build()
        {
            bool first = keys.Count == 0;
            bool onActions = !first && row == ActionRow;
            bool onSide = !first && IsSide(row, col);

            HidePopup();
            foreach (List<Cell> line in keys)
            {
                foreach (Cell cell in line)
                {
                    Remove(cell.Box);
                    cell.Box.Dispose();
                }
            }
            keys.Clear();

            currentLayout = KeyboardLayouts.Current;
            canSwitchLang = KeyboardLayouts.Active.Count > 1;
            string[] items = showSymbols ? currentLayout.Page : currentLayout.Keys;

            int filledRows = (items.Length + Cols - 1) / Cols;
            lastCharRow = filledRows - 1;
            int charRows = Math.Max(DefaultRows, filledRows);
            int totalRows = charRows + 1;
            rowH = totalRows <= DefaultRows + 1
                ? KeyH
                : Math.Max(36, (MaxHeight - (totalRows - 1) * Gap) / totalRows);
            float baseCharSize = Theme.BodySize + 4;
            float baseActionSize = Theme.BodySize;
            curCharSize = rowH < KeyH ? Math.Max(18f, baseCharSize * rowH / KeyH) : baseCharSize;
            float curActionSize = rowH < KeyH ? Math.Max(16f, baseActionSize * rowH / KeyH) : baseActionSize;
            int sideX = charsW + SideGap;

            for (int r = 0; r < charRows; r++)
            {
                int y = r * (rowH + Gap);
                int start = r * Cols;
                int count = Math.Max(0, Math.Min(Cols, items.Length - start));
                var line = new List<Cell>(count + (HasSide(r) ? 1 : 0));
                for (int c = 0; c < count; c++)
                {
                    Span(charsW, Cols, c, out int x, out int w);
                    string val = items[start + c];
                    bool hasVariants = !showSymbols && currentLayout.VariantsFor(val) != null;
                    line.Add(AddTextCell(val, curCharSize, x, y, w, val, dot: hasVariants));
                }
                if (HasSide(r))
                {
                    line.Add(AddSideCell(sideKeys[r], sideX, y, curActionSize));
                }
                keys.Add(line);
            }

            keys.Add(BuildBottomRow(charRows * (rowH + Gap), curActionSize, sideX));
            Size = new Size(width, keys.Count * (rowH + Gap) - Gap);

            if (!first)
            {
                RestoreFocus(onActions, onSide);
            }
            Paint();
        }

        private List<Cell> BuildBottomRow(int y, float fontSize, int sideX)
        {
            var bottom = new List<Cell>(bottomKeys.Length);
            if (AlignActionToSide)
            {
                bottom.Add(AddActionCell(bottomKeys[0], fontSize, 0, y, charsW));
                bottom.Add(AddActionCell(bottomKeys[1], fontSize, sideX, y, sideW));
                return bottom;
            }
            for (int c = 0; c < bottomKeys.Length; c++)
            {
                Span(width, bottomKeys.Length, c, out int x, out int w);
                bottom.Add(AddActionCell(bottomKeys[c], fontSize, x, y, w));
            }
            return bottom;
        }

        private void RestoreFocus(bool onActions, bool onSide)
        {
            if (onActions)
            {
                row = ActionRow;
                col = Math.Min(col, keys[ActionRow].Count - 1);
            }
            else if (onSide)
            {
                col = keys[row].Count - 1;
            }
            else
            {
                row = Math.Min(row, lastCharRow);
                col = Math.Min(col, CharCount(row) - 1);
            }
        }

        private Cell AddSideCell(SideKey key, int x, int y, float labelSize)
        {
            switch (key)
            {
                case SideKey.Delete:
                    return AddIconCell("backspace", x, y, sideW);
                case SideKey.Symbols:
                    return AddTextCell(showSymbols ? currentLayout.Abc : currentLayout.PageCap, labelSize, x, y, sideW);
                case SideKey.Lang:
                    return AddTextCell(currentLayout.Cap, labelSize, x, y, sideW, dim: !canSwitchLang);
                default:
                    return AddIconCell("clear", x, y, sideW);
            }
        }

        private Cell AddActionCell(ActionKey key, float size, int x, int y, int w)
        {
            Cell cell = key.Icon != null ? AddIconCell(key.Icon, x, y, w) : AddTextCell(key.Text, size, x, y, w);
            key.LabelView = cell.Label;
            return cell;
        }

        private Cell AddIconCell(string iconName, int x, int y, int w)
        {
            var box = new View { Position = new Position(x, y), Size = new Size(w, rowH) };
            Widgets.Round(box, KeyRadius);
            int iconSize = Math.Max(24, rowH / 2);
            var img = Widgets.Icon(iconName, iconSize);
            img.Color = Theme.Text;
            img.Position = new Position((w - iconSize) / 2, (rowH - iconSize) / 2);
            box.Add(img);
            Add(box);
            return new Cell { Box = box };
        }

        private int BottomColForChar(int charCol) => AlignActionToSide ? 0 : MapColumn(charCol, Cols, keys[ActionRow].Count);

        private int CharColForBottom(int bottomCol) => AlignActionToSide ? lastCharCol : MapColumn(bottomCol, keys[ActionRow].Count, Cols);

        private Cell AddTextCell(string text, float size, int x, int y, int w, string value = null, bool dim = false,
                                 bool dot = false, View parent = null)
        {
            Color fg = dim ? Theme.TextDim : Theme.Text;
            var key = Widgets.Label(text, size, fg, w, rowH);
            Widgets.Bold(key);
            key.HorizontalAlignment = HorizontalAlignment.Center;
            key.VerticalAlignment = VerticalAlignment.Center;
            Widgets.Round(key, KeyRadius);
            if (dot)
            {
                var mark = Widgets.Rounded(Theme.TextDim, 6, 6, 3);
                mark.Position = new Position(w - 13, 7);
                key.Add(mark);
            }
            key.Position = new Position(x, y);
            (parent ?? this).Add(key);
            return new Cell { Box = key, Label = key, Value = value, Dim = dim, Fg = fg };
        }

        private void HidePopup()
        {
            inPopup = false;
            popupAnchor = null;
            popupCells.Clear();
            if (popup != null)
            {
                Remove(popup);
                popup.Dispose();
                popup = null;
            }
        }

        private void SyncPopup()
        {
            if (!focused || showSymbols || row >= ActionRow || IsSide(row, col))
            {
                HidePopup();
                return;
            }
            Cell anchor = keys[row][col];
            string[] variants = currentLayout.VariantsFor(anchor.Value);
            if (variants == null)
            {
                HidePopup();
                return;
            }
            if (popupAnchor == anchor)
            {
                return;
            }
            HidePopup();
            popupAnchor = anchor;

            int cellW = Math.Max(48, (int)anchor.Box.SizeWidth);
            int pad = Gap;
            int popW = variants.Length * cellW + (variants.Length - 1) * Gap + pad * 2;
            int popH = rowH + pad * 2;
            int popX = Math.Max(0, Math.Min(width - popW, (int)anchor.Box.PositionX - pad));
            int popY = (int)anchor.Box.PositionY - popH - Gap / 2;

            popup = Widgets.Box(Theme.Background, popW, popH);
            Widgets.Round(popup, KeyRadius + 2);
            popup.Position = new Position(popX, popY);
            for (int i = 0; i < variants.Length; i++)
            {
                popupCells.Add(AddTextCell(variants[i], curCharSize, pad + i * (cellW + Gap), pad, cellW, variants[i], parent: popup));
            }
            Add(popup);
        }

        // Exact pixel span for column c of n inside areaW with Gap between cells, so edges align cleanly.
        private static void Span(int areaW, int n, int c, out int x, out int w)
        {
            int x0 = c * (areaW + Gap) / n;
            int x1 = (c + 1) * (areaW + Gap) / n - Gap;
            x = x0;
            w = x1 - x0;
        }

        private static void PaintCell(Cell cell, Color bg, Color fg)
        {
            if (!ReferenceEquals(cell.Bg, bg))
            {
                cell.Bg = bg;
                cell.Box.BackgroundColor = bg;
            }
            if (cell.Label != null && !ReferenceEquals(cell.Fg, fg))
            {
                cell.Fg = fg;
                cell.Label.TextColor = fg;
            }
        }

        private void Paint()
        {
            SyncPopup();
            for (int r = 0; r < keys.Count; r++)
            {
                for (int c = 0; c < keys[r].Count; c++)
                {
                    Cell cell = keys[r][c];
                    bool f = focused && !inPopup && r == row && c == col;
                    bool anchor = focused && inPopup && r == row && c == col;
                    bool bright = r == ActionRow && bottomKeys[c].Highlight;
                    Color bg = f ? Theme.Accent : (anchor || bright) ? Theme.SurfaceHigh : Theme.Surface;
                    Color fg = (cell.Dim && !f) ? Theme.TextDim : Theme.Text;
                    PaintCell(cell, bg, fg);
                }
            }
            for (int i = 0; i < popupCells.Count; i++)
            {
                bool pf = focused && inPopup && i == popupCol;
                PaintCell(popupCells[i], pf ? Theme.Accent : Theme.SurfaceHigh, Theme.Text);
            }
        }
    }
}
