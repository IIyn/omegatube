using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using OmegaTube.Data;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;
using static OmegaTube.I18n;

namespace OmegaTube.Ui
{
    // "Save to..." of a video, as on YouTube: Watch later and the account's playlists with a check mark on those
    // holding the video (OK adds / removes it at once). "New playlist" (OfferCreate, off for now) turns the dialog
    // into a small form (title typed with the TextEntry keyboard, visibility Private / Unlisted / Public, Create)
    // that creates the playlist with the video in it. Opened through App.SaveToPlaylist; Back steps back, then closes.
    public class SaveToPlaylistDialog : View, IModal
    {
        private enum Step { Loading, List, Form }

        private static readonly string[] Privacies = { "PRIVATE", "UNLISTED", "PUBLIC" };
        private const int ListW = 820, FormW = 900, FormH = 560, FieldW = FormW - 120;
        private const int MaxTitle = 150;   // YouTube's limit for a playlist title
        // "New playlist" is not offered: YouTube refuses playlist/create to a TV sign-in (400 FAILED_PRECONDITION with
        // the TV client, the token rejected by every other client, the Data API disabled for the TV's project).
        // The form stays for the planned offline (no Google account) playlists.
        private static readonly bool OfferCreate = false;   // (not const: no unreachable-code warnings)

        private readonly App app;
        private readonly VideoItem video;
        private readonly Action<string> toast;   // the owner screen's toast, for what happened once closed
        private readonly ListPanel list;
        private readonly TextLabel note;         // loading / error line under the list
        private readonly HashSet<string> pending = new HashSet<string>();   // playlists with an edit on its way
        private List<PlaylistOption> options = new List<PlaylistOption>();
        private Step step = Step.Loading;
        private bool closed;

        // The form
        private View form;
        private Widgets.PillButton titleField, privacyField, createButton, cancelButton;
        private TextEntry entry;
        private string newTitle = "";
        private int privacy;     // index in Privacies
        private int formRow;     // 0 title, 1 visibility, 2 buttons
        private bool onCancel;   // buttons row: Cancel has the focus
        private bool creating;

        public event Action Closed;

        public SaveToPlaylistDialog(App app, VideoItem video, Action<string> toast)
        {
            this.app = app;
            this.video = video;
            this.toast = toast;
            Size = new Size(1920, 1080);
            BackgroundColor = Theme.Scrim;
            list = new ListPanel();
            Add(list);
            note = Widgets.Label(T("Loading your playlists…"), Theme.BodySize + 2, Color.White, 1400, 60);
            note.HorizontalAlignment = HorizontalAlignment.Center;
            note.VerticalAlignment = VerticalAlignment.Center;
            note.Position = new Position(260, 510);
            Add(note);
            UiGuard.Fire("SaveToPlaylist.load", Load);
        }

        public static string PrivacyName(string privacy) => privacy switch
        {
            "PUBLIC" => T("Public"),
            "UNLISTED" => T("Unlisted"),
            _ => T("Private"),
        };

        private async Task Load()
        {
            List<PlaylistOption> got = await YouTube.PlaylistOptions(video.Id);
            if (closed)
            {
                return;
            }
            if (got == null)
            {
                Close();
                toast(T("Could not load your playlists"));
                return;
            }
            options = got;
            ShowList(0);
        }

        // ---------------------------------------------------------------- the list

        private void ShowList(int focusIndex)
        {
            step = Step.List;
            var items = new List<ListPanel.Item>();
            foreach (PlaylistOption o in options)
            {
                items.Add(new ListPanel.Item { Text = o.Title, Detail = PrivacyName(o.Privacy), Checked = o.Contains });
            }
            if (OfferCreate)
            {
                items.Add(new ListPanel.Item { Text = T("New playlist"), Icon = "add" });
            }
            // ListPanel places itself by its bottom-right corner: centre it from its height.
            int height = 84 + Math.Min(8, items.Count) * 66 + 14;
            int bottom = (1080 + height) / 2;
            list.Open(T("Save to…"), items, (1920 + ListW) / 2, bottom, ListW, focusIndex);
            note.Text = "";
            note.PositionY = bottom + 20;
            form?.Hide();
        }

        private void ListKey(string key)
        {
            switch (key)
            {
                case "Up":
                    list.Move(-1);
                    break;
                case "Down":
                    list.Move(1);
                    break;
                case "Return":
                    if (list.Index >= options.Count)
                    {
                        if (OfferCreate)
                        {
                            ShowForm();
                        }
                    }
                    else
                    {
                        PlaylistOption o = options[list.Index];
                        int index = list.Index;
                        UiGuard.Fire("SaveToPlaylist.toggle", () => Toggle(o, index));
                    }
                    break;
                case "XF86Back":
                case "Escape":
                    Close();
                    break;
            }
        }

        // Adds the video to / removes it from that playlist right away (the check mark first, undone on failure).
        private async Task Toggle(PlaylistOption o, int index)
        {
            if (!pending.Add(o.Id))
            {
                return;
            }
            bool add = !o.Contains;
            o.Contains = add;
            list.SetChecked(index, add);
            string error = await YouTube.PlaylistEdit(o.Id, video.Id, add);
            pending.Remove(o.Id);
            if (closed)
            {
                if (error == null)
                {
                    toast(add ? T("Saved to {0}", o.Title) : T("Removed from {0}", o.Title));
                }
                return;
            }
            if (error != null)
            {
                Tizen.Log.Warn("OmegaTube", "playlist edit: " + error);
                o.Contains = !add;
                if (step == Step.List)
                {
                    list.SetChecked(index, !add);
                }
                note.Text = T("Could not update {0}", o.Title);
                return;
            }
            app.Home?.InvalidatePlaylists();
            note.Text = add ? T("Saved to {0}", o.Title) : T("Removed from {0}", o.Title);
        }

        // ---------------------------------------------------------------- the "New playlist" form

        private void ShowForm()
        {
            step = Step.Form;
            list.Hide();
            note.Text = "";
            if (form == null)
            {
                form = Widgets.Panel(Theme.Panel, FormW, FormH, Theme.PanelRadius);
                form.Position = new Position((1920 - FormW) / 2, (1080 - FormH) / 2);
                Add(form);
                var heading = Widgets.Bold(Widgets.Label(T("New playlist"), Theme.TitleSize, Theme.Text, FieldW, 60));
                heading.Position = new Position(60, 40);
                form.Add(heading);
                titleField = new Widgets.PillButton("", "playlist_add", FieldW, 84);
                titleField.Position = new Position(60, 130);
                form.Add(titleField);
                privacyField = new Widgets.PillButton("", null, FieldW, 84);
                privacyField.Position = new Position(60, 240);
                form.Add(privacyField);
                createButton = new Widgets.PillButton(T("Create"), "check", 300);
                createButton.Position = new Position(FormW / 2 - 300 - 20, FormH - 76 - 60);
                form.Add(createButton);
                cancelButton = new Widgets.PillButton(T("Cancel"), null, 300);
                cancelButton.Position = new Position(FormW / 2 + 20, FormH - 76 - 60);
                form.Add(cancelButton);
            }
            // The form sits in the middle: its note goes under it.
            note.PositionY = form.PositionY + FormH + 20;
            form.Show();
            formRow = newTitle.Length == 0 ? 0 : 2;
            onCancel = false;
            RefreshForm();
        }

        private void RefreshForm()
        {
            titleField.Text = newTitle.Length > 0 ? newTitle : T("Title (OK to type it)");
            privacyField.Text = "‹  " + T("Visibility: {0}", PrivacyName(Privacies[privacy])) + "  ›";
            createButton.Text = creating ? T("Creating…") : T("Create");
            titleField.SetFocused(formRow == 0);
            privacyField.SetFocused(formRow == 1);
            createButton.SetFocused(formRow == 2 && !onCancel);
            cancelButton.SetFocused(formRow == 2 && onCancel);
        }

        private void FormKey(string key)
        {
            if (creating)
            {
                return;
            }
            switch (key)
            {
                case "Up":
                    formRow = Math.Max(0, formRow - 1);
                    break;
                case "Down":
                    formRow = Math.Min(2, formRow + 1);
                    break;
                case "Left":
                case "Right":
                    if (formRow == 1)
                    {
                        privacy = (privacy + (key == "Right" ? 1 : Privacies.Length - 1)) % Privacies.Length;
                    }
                    else if (formRow == 2)
                    {
                        onCancel = key == "Right";
                    }
                    break;
                case "Return":
                    if (formRow == 0)
                    {
                        OpenEntry();
                        return;
                    }
                    if (formRow == 1)
                    {
                        privacy = (privacy + 1) % Privacies.Length;
                    }
                    else if (onCancel)
                    {
                        ShowList(options.Count);
                        return;
                    }
                    else if (newTitle.Length == 0)
                    {
                        OpenEntry();   // a playlist needs a title
                        return;
                    }
                    else
                    {
                        UiGuard.Fire("SaveToPlaylist.create", Create);
                    }
                    break;
                case "XF86Back":
                case "Escape":
                    ShowList(options.Count);
                    return;
            }
            RefreshForm();
        }

        private void OpenEntry()
        {
            entry = new TextEntry(T("Playlist title"), T("Title…"), newTitle, MaxTitle, T("OK"));
            entry.Done = text => UiGuard.Run("SaveToPlaylist.title", () =>
            {
                if (text != null)
                {
                    newTitle = text;
                    formRow = 2;   // next: Create
                    onCancel = false;
                }
                Remove(entry);
                entry.Dispose();
                entry = null;
                RefreshForm();
            });
            Add(entry);
        }

        private async Task Create()
        {
            creating = true;
            note.Text = "";
            RefreshForm();
            string title = newTitle, privacyStatus = Privacies[privacy];
            (string id, string error) = await YouTube.PlaylistCreate(title, privacyStatus, video.Id);
            creating = false;
            if (closed)
            {
                return;
            }
            if (error != null)
            {
                Tizen.Log.Warn("OmegaTube", "playlist create: " + error);
                note.Text = T("Playlist not created: {0}", error);
                RefreshForm();
                return;
            }
            app.Home?.InvalidatePlaylists();
            Close();
            toast(T("Saved to {0}", title));
        }

        // ---------------------------------------------------------------- IModal

        public bool OnKey(string key)
        {
            if (entry != null)
            {
                entry.Key(key);
                return true;
            }
            switch (step)
            {
                case Step.Loading:
                    if (key == "XF86Back" || key == "Escape")
                    {
                        Close();
                    }
                    break;
                case Step.List:
                    ListKey(key);
                    break;
                case Step.Form:
                    FormKey(key);
                    break;
            }
            return true;
        }

        private void Close()
        {
            if (closed)
            {
                return;
            }
            closed = true;
            Unparent();
            Closed?.Invoke();
            Dispose();
        }
    }
}
