using System;

namespace OmegaTube.Data
{
    // Card artwork. This app has always asked YouTube for mqdefault (320x180), which is right for the 352 px cards of
    // Omega and Glorious and is what those keep. A card can be much bigger than that — Tube draws its stills 660 px
    // wide, so mqdefault is a 2x upscale and the wall looks soft — and the card is the only thing that knows how big
    // it is drawn. So it asks for the file that matches: the same picture, at the size the card actually uses.
    public static class Thumbs
    {
        private const string Small = "/mqdefault.jpg";

        // The drawn width in design pixels -> the ytimg file. hq720 is 1280x720; it is only used where the card is
        // big enough to need it, so the small cards keep the bytes they have always fetched.
        public static string Url(string url, int drawnWidth)
        {
            if (string.IsNullOrEmpty(url) || !url.Contains(Small))
            {
                return url;   // not a ytimg still (a playlist cover, an empty id): leave it alone
            }
            string name = drawnWidth >= 480 ? "/hq720.jpg" : drawnWidth >= 240 ? "/hqdefault.jpg" : Small;
            if (name == Small)
            {
                return url;
            }
            return url.Substring(0, url.IndexOf(Small, StringComparison.Ordinal)) + name;
        }
    }
}
