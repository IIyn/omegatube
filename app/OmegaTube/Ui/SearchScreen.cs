using System.Collections.Generic;
using System.Threading.Tasks;
using OmegaTube.Config;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;
using static OmegaTube.I18n;

namespace OmegaTube.Ui
{
    // On-screen keyboard (OnScreenKeyboard.cs, in the user's layouts) + live suggestions + one row of results.
    public class SearchScreen : Screen
    {
        private enum KeyAction { Space, Delete, Clear, Search }
        private const int KeyW = 86, KeyH = 72, KeyGap = 8;
        private const int KbX = 80, KbY = 190;

        private enum Zone { Keyboard, Suggestions, AddButton, Results }

        private readonly TextLabel queryLabel;
        private readonly TextLabel addButton;
        private readonly OnScreenKeyboard keyboard;
        private readonly List<TextLabel> suggestionLabels = new List<TextLabel>();
        private readonly View resultsHost;
        private List<string> suggestions = new List<string>();
        private FeedRow results;
        private string query = "";
        private Zone zone = Zone.Keyboard;
        private int suggestionIndex;
        private int suggestGeneration;

        public SearchScreen(App app) : base(app)
        {
            Root.BackgroundColor = Theme.Background;

            var box = Widgets.Box(Theme.Surface, 900, 80);
            box.Position = new Position(KbX, 70);
            Root.Add(box);
            queryLabel = Widgets.Label("", Theme.TitleSize, Theme.Text, 860, 80);
            queryLabel.Position = new Position(20, 0);
            queryLabel.VerticalAlignment = VerticalAlignment.Center;
            box.Add(queryLabel);

            addButton = Widgets.Label("  + " + T("Add to menu") + "  ", Theme.BodySize, Theme.Text, 0, 0);
            addButton.Position = new Position(KbX + 930, 86);
            addButton.BackgroundColor = Theme.Surface;
            addButton.Hide();
            Root.Add(addButton);

            // The action keys' labels, in KeyAction's order.
            keyboard = new OnScreenKeyboard(KeyW, KeyH, KeyGap, new System.Func<string>[]
            {
                () => T("Space"), () => "← " + T("Delete"), () => T("Clear"), () => T("Search"),
            }, repeatAction: (int)KeyAction.Delete);
            keyboard.Position = new Position(KbX, KbY);
            keyboard.Typed = s =>
            {
                query += s;
                QueryChanged();
            };
            keyboard.Pressed = i => PressAction((KeyAction)i);
            Root.Add(keyboard);

            var sugTitle = Widgets.Label(T("Suggestions"), Theme.BodySize, Theme.TextDim, 700);
            sugTitle.Position = new Position(1060, 190);
            Root.Add(sugTitle);
            for (int i = 0; i < 7; i++)
            {
                var s = Widgets.Label("", Theme.BodySize + 2, Theme.Text, 780, 50);
                s.Position = new Position(1060, 240 + i * 54);
                s.VerticalAlignment = VerticalAlignment.Center;
                Root.Add(s);
                suggestionLabels.Add(s);
            }

            resultsHost = new View { Position = new Position(KbX - Theme.FocusMargin, 610), Size = new Size(1920 - KbX + Theme.FocusMargin, 470),
                                     ClippingMode = ClippingModeType.ClipChildren };
            Root.Add(resultsHost);
            UpdateFocus();
        }

        // The user may have changed the layouts in Settings since the last visit.
        public override void OnShow()
        {
            base.OnShow();
            keyboard.Relabel();
            UpdateFocus();
        }

        // OK held down on a letter must not type it later into a hidden screen.
        public override void OnHide()
        {
            base.OnHide();
            keyboard.Focused = false;
        }

        private int SuggestionCount => System.Math.Min(suggestions.Count, suggestionLabels.Count);

        private void UpdateFocus()
        {
            queryLabel.Text = query.Length > 0 ? query + "_" : T("Search YouTube…");
            queryLabel.TextColor = query.Length > 0 ? Theme.Text : Theme.TextDim;
            keyboard.Focused = zone == Zone.Keyboard;
            for (int i = 0; i < suggestionLabels.Count; i++)
            {
                suggestionLabels[i].Text = i < suggestions.Count ? "  " + suggestions[i] : "";
                suggestionLabels[i].BackgroundColor = zone == Zone.Suggestions && i == suggestionIndex
                    ? Theme.SurfaceFocused : Color.Transparent;
            }
            addButton.BackgroundColor = zone == Zone.AddButton ? Theme.Accent : Theme.Surface;
            results?.SetFocused(zone == Zone.Results);
        }

        public override bool OnKey(string key)
        {
            switch (zone)
            {
                case Zone.Keyboard:
                    return KeyboardKey(key);
                case Zone.Suggestions:
                    if (key == "Up")
                    {
                        suggestionIndex--;
                        if (suggestionIndex < 0)
                        {
                            suggestionIndex = 0;
                        }
                    }
                    else if (key == "Down")
                    {
                        suggestionIndex = System.Math.Min(SuggestionCount - 1, suggestionIndex + 1);
                    }
                    else if (key == "Left")
                    {
                        zone = Zone.Keyboard;
                    }
                    else if (key == "Return" && suggestionIndex < suggestions.Count)
                    {
                        query = suggestions[suggestionIndex];
                        RunSearch();
                    }
                    else if (key == "XF86Back" || key == "Escape")
                    {
                        zone = Zone.Keyboard;
                    }
                    break;
                case Zone.AddButton:
                    if (key == "Down" || key == "XF86Back" || key == "Escape")
                    {
                        zone = Zone.Keyboard;
                    }
                    else if (key == "Return")
                    {
                        AddToHome();
                    }
                    break;
                case Zone.Results:
                    if (key == "Up" || key == "XF86Back" || key == "Escape")
                    {
                        zone = Zone.Keyboard;
                        keyboard.FocusActionRow();
                    }
                    else if (key == "Left")
                    {
                        results.Move(-1);
                    }
                    else if (key == "Right")
                    {
                        results.Move(1);
                    }
                    else if (key == "Return" && results.FocusedItem != null)
                    {
                        App.Play(results.FocusedItem);
                    }
                    break;
            }
            UpdateFocus();
            return true;
        }

        // The keyboard paints itself, and Typed / Pressed refresh the screen: only a move out of it is left here.
        private bool KeyboardKey(string key)
        {
            if (keyboard.Key(key))
            {
                return true;
            }
            switch (key)
            {
                case "Up":
                    if (results != null)
                    {
                        zone = Zone.AddButton;
                    }
                    break;
                case "Down":
                    if (results != null && results.Count > 0)
                    {
                        zone = Zone.Results;
                    }
                    break;
                case "Right":
                    if (SuggestionCount > 0)
                    {
                        zone = Zone.Suggestions;
                        suggestionIndex = 0;
                    }
                    break;
                case "Left":   // back to the home rail
                case "XF86Back":
                case "Escape":
                    return false;
            }
            UpdateFocus();
            return true;
        }

        private void PressAction(KeyAction action)
        {
            switch (action)
            {
                case KeyAction.Space:
                    query += " ";
                    break;
                case KeyAction.Delete:
                    if (query.Length > 0)
                    {
                        query = query.Substring(0, query.Length - 1);
                    }
                    break;
                case KeyAction.Clear:
                    query = "";
                    break;
                case KeyAction.Search:
                    RunSearch();
                    return;
            }
            QueryChanged();
        }

        // Also called for a letter typed when OK comes up, outside OnKey: the screen updates itself.
        private void QueryChanged()
        {
            UiGuard.Fire("SearchScreen.RefreshSuggestions", RefreshSuggestions);
            UpdateFocus();
        }

        // Debounced: only the latest keystroke's request updates the list.
        private async Task RefreshSuggestions()
        {
            int generation = ++suggestGeneration;
            await Task.Delay(250);
            if (generation != suggestGeneration)
            {
                return;
            }
            List<string> list = query.Trim().Length == 0 ? new List<string>() : await YouTubeSuggest(query);
            if (generation != suggestGeneration)
            {
                return;
            }
            suggestions = list;
            if (zone == Zone.Suggestions && SuggestionCount == 0)
            {
                zone = Zone.Keyboard;
            }
            UpdateFocus();
        }

        private static Task<List<string>> YouTubeSuggest(string q) => Data.YouTube.Suggest(q);

        private void RunSearch()
        {
            string q = query.Trim();
            if (q.Length == 0)
            {
                return;
            }
            if (results != null)
            {
                resultsHost.Remove(results);
                results.Dispose();
            }
            results = new FeedRow(T("Results for “{0}”", q), q, 1920 - KbX);
            resultsHost.Add(results);
            addButton.Show();
            zone = Zone.Keyboard;
            UiGuard.Fire("SearchScreen.LoadResults", LoadResults);
        }

        private async Task LoadResults()
        {
            FeedRow row = results;
            await row.Load();
            if (row == results && row.Count > 0 && zone == Zone.Keyboard)
            {
                zone = Zone.Results;
                UpdateFocus();
            }
        }

        private void AddToHome()
        {
            string q = results?.Query;
            if (string.IsNullOrEmpty(q))
            {
                return;
            }
            App.Config.HomeRows.Add(new HomeRow { Title = q, Query = q, Icon = HomeRow.GuessIcon(q) });
            App.Config.Save();
            App.Home.InvalidateRows();
            addButton.Text = "  ✓ " + T("Added to menu") + "  ";
        }
    }
}
