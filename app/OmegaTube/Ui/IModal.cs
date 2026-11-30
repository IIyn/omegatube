using System;

namespace OmegaTube.Ui
{
    // A modal view over the current screen (ConfirmDialog, SaveToPlaylistDialog): App adds it to the window, gives
    // it every key while it is open and forgets it when Closed fires (the modal removes and disposes itself).
    public interface IModal
    {
        // Every key goes here while the modal is open (the return value is informative only).
        bool OnKey(string key);

        event Action Closed;
    }
}
