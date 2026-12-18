using System.Collections.Generic;
using OmegaTube.Config;

namespace OmegaTube.Ui
{
    // Layouts of the on-screen keyboard (OnScreenKeyboard.cs) and the choice between them.
    // A layout is the digits row and three rows of letters in the language's own shape (a row may be shorter than
    // another: the keyboard centres it). Letters with accents are not keys of their own: holding OK on a letter
    // offers them (é è ê… on e), the layout's own language first, then the script's other ones.
    // The user picks a main layout and, optionally, a second one in Settings > General; with two, the keyboard shows
    // a key that switches between them.
    public static class KeyLayouts
    {
        public class Layout
        {
            public readonly string Id;          // language code (as in I18n.Codes), stored in config.json
            public readonly string Name;        // shown in Settings, in its own language
            public readonly string Short;       // label of the switch key when this layout is the one it leads to
            public readonly string Letters;     // label of the key that leaves the symbols page
            public readonly bool QwertySecond;  // QWERTY comes as second layout unless the user picked one
            public readonly string[][] Rows;
            public readonly int Widest;         // keys in the longest row: sets the key width
            private readonly Dictionary<string, string[]> variants = new Dictionary<string, string[]>();

            // rows: the letters, under the digits. own: the language's variants, offered before the script's.
            public Layout(string id, string name, string shortName, string letters, bool qwertySecond,
                          Dictionary<string, string> script, Dictionary<string, string> own, string[] rows)
            {
                Id = id;
                Name = name;
                Short = shortName;
                Letters = letters;
                QwertySecond = qwertySecond;
                Rows = new string[rows.Length + 1][];
                Rows[0] = Digits.Split(' ');
                for (int r = 0; r < rows.Length; r++)
                {
                    Rows[r + 1] = rows[r].Split(' ');
                }
                foreach (string[] row in Rows)
                {
                    Widest = System.Math.Max(Widest, row.Length);
                    foreach (string key in row)
                    {
                        var list = new List<string>();
                        foreach (Dictionary<string, string> table in new[] { own, script, Shifted })
                        {
                            if (table == null || !table.TryGetValue(key, out string v))
                            {
                                continue;
                            }
                            foreach (string s in v.Split(' '))
                            {
                                if (s != key && !list.Contains(s) && list.Count < MaxVariants)
                                {
                                    list.Add(s);
                                }
                            }
                        }
                        if (list.Count > 0)
                        {
                            variants[key] = list.ToArray();
                        }
                    }
                }
            }

            // Variants of a key held down, without the key itself; empty when it has none.
            public string[] Variants(string key) => variants.TryGetValue(key, out string[] v) ? v : None;
        }

        // Longest row of any layout (the keyboards create this many keys per row and hide the unused ones), and the
        // most variants a key offers.
        public const int MaxColumns = 12, MaxVariants = 10;

        private const string Digits = "1 2 3 4 5 6 7 8 9 0";
        private static readonly string[] None = new string[0];

        // The digits' shifted signs, as on a computer keyboard (US).
        private static readonly Dictionary<string, string> Shifted = new Dictionary<string, string>
        {
            ["1"] = "!", ["2"] = "@", ["3"] = "#", ["4"] = "$ €", ["5"] = "%", ["6"] = "^", ["7"] = "&", ["8"] = "*",
            ["9"] = "(", ["0"] = ")",
        };

        // Accents of the Latin languages, and the punctuation kept on the letter pages.
        private static readonly Dictionary<string, string> LatinAccents = new Dictionary<string, string>
        {
            ["a"] = "á à â ä ã å ą ā æ", ["c"] = "ç č ć", ["d"] = "ď", ["e"] = "é è ê ë ě ę ē", ["g"] = "ğ",
            ["i"] = "í ì î ï ı", ["l"] = "ł", ["n"] = "ñ ň ń", ["o"] = "ó ò ô ö õ ø ő œ", ["r"] = "ř",
            ["s"] = "š ś ş ß", ["t"] = "ť", ["u"] = "ú ù û ü ů ű ū", ["y"] = "ý ÿ", ["z"] = "ž ź ż",
            [","] = "' ; :", ["."] = "… ! ?", ["-"] = "_ – —", ["'"] = "\" ’ « »",
        };
        private static readonly Dictionary<string, string> CyrillicAccents = new Dictionary<string, string>
        {
            ["е"] = "ё є", ["ь"] = "ъ", ["и"] = "і ї", ["г"] = "ґ", ["у"] = "ў", ["э"] = "є", ["і"] = "ї",
            [","] = "; :", ["."] = "… ! ?", ["-"] = "_ – —", ["'"] = "ʼ ’ « » \"",
        };
        private static readonly Dictionary<string, string> GreekAccents = new Dictionary<string, string>
        {
            ["α"] = "ά", ["ε"] = "έ", ["η"] = "ή", ["ι"] = "ί ϊ ΐ", ["ο"] = "ό", ["υ"] = "ύ ϋ ΰ", ["ω"] = "ώ",
            [","] = "; :", ["."] = "… ! ;", ["-"] = "_ – —",
        };

        // Pairs of a key and its variants.
        private static Dictionary<string, string> Accents(params string[] pairs)
        {
            var d = new Dictionary<string, string>();
            for (int i = 0; i + 1 < pairs.Length; i += 2)
            {
                d[pairs[i]] = pairs[i + 1];
            }
            return d;
        }

        private static Layout Latin(string id, string name, Dictionary<string, string> own, params string[] rows) =>
            new Layout(id, name, id.ToUpperInvariant(), "abc", false, LatinAccents, own, rows);

        // Scripts without Latin letters: QWERTY comes as second layout, since most channel and brand names are Latin.
        private static Layout NonLatin(string id, string name, string shortName, string letters,
                                       Dictionary<string, string> script, Dictionary<string, string> own, params string[] rows) =>
            new Layout(id, name, shortName, letters, true, script, own, rows);

        // As on a phone keyboard, the apostrophe is held on the comma.
        public static readonly Layout English = Latin("en", "English (QWERTY)", null,
            "q w e r t y u i o p", "a s d f g h j k l", "z x c v b n m , . -");
        public static readonly Layout French = Latin("fr", "Français (AZERTY)",
            Accents("e", "é è ê ë", "a", "à â æ", "c", "ç", "u", "ù û ü", "i", "î ï", "o", "ô œ", "y", "ÿ", ".", ","),
            "a z e r t y u i o p", "q s d f g h j k l m", "w x c v b n é ' . -");
        public static readonly Layout Spanish = Latin("es", "Español (QWERTY)",
            Accents("a", "á", "e", "é", "i", "í", "o", "ó", "u", "ú ü", "n", "ñ", ".", "¿ ¡ … ! ?"),
            "q w e r t y u i o p", "a s d f g h j k l ñ", "z x c v b n m , . -");
        public static readonly Layout German = Latin("de", "Deutsch (QWERTZ)",
            Accents("a", "ä", "o", "ö", "u", "ü", "s", "ß"),
            "q w e r t z u i o p ü", "a s d f g h j k l ö ä", "y x c v b n m , . -");
        public static readonly Layout Italian = Latin("it", "Italiano (QWERTY)",
            Accents("a", "à", "e", "è é", "i", "ì", "o", "ò", "u", "ù"),
            "q w e r t y u i o p", "a s d f g h j k l '", "z x c v b n m , . -");
        public static readonly Layout Portuguese = Latin("pt", "Português (QWERTY)",
            Accents("a", "ã á â à", "e", "é ê", "i", "í", "o", "õ ó ô", "u", "ú ü"),
            "q w e r t y u i o p", "a s d f g h j k l ç", "z x c v b n m , . -");
        public static readonly Layout Dutch = Latin("nl", "Nederlands (QWERTY)",
            Accents("e", "ë é è", "i", "ï", "u", "ü", "o", "ö"),
            "q w e r t y u i o p", "a s d f g h j k l", "z x c v b n m , . -");
        public static readonly Layout Swedish = Latin("sv", "Svenska (QWERTY)", Accents("e", "é"),
            "q w e r t y u i o p å", "a s d f g h j k l ö ä", "z x c v b n m , . -");
        public static readonly Layout Norwegian = Latin("no", "Norsk (QWERTY)", Accents("e", "é è ê", "o", "ó ò ô"),
            "q w e r t y u i o p å", "a s d f g h j k l ø æ", "z x c v b n m , . -");
        public static readonly Layout Danish = Latin("da", "Dansk (QWERTY)", Accents("e", "é"),
            "q w e r t y u i o p å", "a s d f g h j k l æ ø", "z x c v b n m , . -");
        public static readonly Layout Polish = Latin("pl", "Polski (QWERTY)",
            Accents("a", "ą", "c", "ć", "e", "ę", "l", "ł", "n", "ń", "o", "ó", "s", "ś", "z", "ż ź"),
            "q w e r t y u i o p", "a s d f g h j k l", "z x c v b n m , . -");
        public static readonly Layout Czech = Latin("cs", "Čeština (QWERTZ)",
            Accents("e", "ě é", "s", "š", "c", "č", "r", "ř", "z", "ž", "y", "ý", "a", "á", "i", "í", "u", "ú ů",
                    "d", "ď", "t", "ť", "n", "ň", "o", "ó"),
            "q w e r t z u i o p ú", "a s d f g h j k l ů", "y x c v b n m , . -");
        public static readonly Layout Slovak = Latin("sk", "Slovenčina (QWERTZ)",
            Accents("l", "ľ ĺ", "s", "š", "c", "č", "t", "ť", "z", "ž", "y", "ý", "a", "á ä", "i", "í", "e", "é",
                    "o", "ó ô", "r", "ŕ", "d", "ď", "n", "ň", "u", "ú"),
            "q w e r t z u i o p ú ä", "a s d f g h j k l ô ň", "y x c v b n m , . -");
        public static readonly Layout Hungarian = Latin("hu", "Magyar (QWERTZ)",
            Accents("o", "ö ó ő", "u", "ü ú ű"),
            "q w e r t z u i o p ő ú", "a s d f g h j k l é á ű", "í y x c v b n m , . -");
        // ș and ț take a comma below; the cedilla forms (ş ţ) are Turkish.
        public static readonly Layout Romanian = Latin("ro", "Română (QWERTY)",
            Accents("a", "â ă", "i", "î", "s", "ș", "t", "ț"),
            "q w e r t y u i o p ă", "a s d f g h j k l ș ț", "z x c v b n m , . -");
        public static readonly Layout Turkish = Latin("tr", "Türkçe (Q)", null,
            "q w e r t y u ı o p ğ ü", "a s d f g h j k l ş i", "z x c v b n m ö ç , .");
        // ЙЦУКЕН; ё (apart on a physical keyboard) is held on е.
        public static readonly Layout Russian = NonLatin("ru", "Русский (ЙЦУКЕН)", "РУ", "абв", CyrillicAccents,
            Accents("е", "ё"),
            "й ц у к е н г ш щ з х ъ", "ф ы в а п р о л д ж э", "я ч с м и т ь б ю , . -");
        public static readonly Layout Ukrainian = NonLatin("uk", "Українська (ЙЦУКЕН)", "УК", "абв", CyrillicAccents,
            Accents("г", "ґ", "'", "ʼ ’", ",", "-"),
            "й ц у к е н г ш щ з х ї", "ф і в а п р о л д ж є", "я ч с м и т ь б ю ' , .");
        public static readonly Layout Greek = NonLatin("el", "Ελληνικά", "ΕΛ", "αβγ", GreekAccents, null,
            "; ς ε ρ τ υ θ ι ο π", "α σ δ φ γ η ξ κ λ", "ζ χ ψ ω β ν μ , . -");

        // Second page of every layout: punctuation and symbols (the accents are held on the letters).
        public static readonly Layout Symbols = new Layout("", "", "", "", false, null,
            Accents("?", "¿", "!", "¡", "-", "– —", "\"", "„ “ ” « »", "'", "‘ ’ ‚ `", "$", "¢ ¥ ₽ ₴ ₺", "%", "‰",
                    ".", "…", "*", "•", "/", "\\", "=", "≠ ≈", "+", "±"),
            new[] { "! ? @ # & % * + = /", "( ) \" ' : ; _ - ~ |", ", . € $ £ « » ° ^ \\" });

        // Layouts offered in Settings, in this order.
        public static readonly Layout[] All =
        {
            English, French, Spanish, German, Italian, Portuguese, Dutch, Swedish, Norwegian, Danish, Polish, Czech,
            Slovak, Hungarian, Romanian, Turkish, Russian, Ukrainian, Greek,
        };

        // The app's settings, set once at startup.
        public static AppConfig Config;

        private static List<Layout> layouts;   // the user's layouts, built from Config when first needed
        private static int current;            // index in layouts of the one shown

        // The user's layouts: one or two, the main one first.
        public static List<Layout> Layouts
        {
            get
            {
                if (layouts == null)
                {
                    layouts = Build(Config);
                    current = System.Math.Max(0, layouts.FindIndex(l => l.Id == Config.KeyboardLayoutLast));
                }
                return layouts;
            }
        }

        // The layout a keyboard shows, and the one the switch key leads to.
        public static Layout Current => Layouts[current];
        public static Layout Next => Layouts[(current + 1) % Layouts.Count];

        // Remembered in config.json: the keyboard opens on the layout used last, also after a restart.
        public static void Switch()
        {
            current = (current + 1) % Layouts.Count;
            Config.KeyboardLayoutLast = Current.Id;
            Config.Save();
        }

        // The layouts changed in Settings: built again, and the keyboard opens on the main one.
        public static void Invalidate()
        {
            layouts = null;
            Config.KeyboardLayoutLast = "";
        }

        public static Layout Find(string id)
        {
            foreach (Layout l in All)
            {
                if (l.Id == id)
                {
                    return l;
                }
            }
            return null;
        }

        // The layout used until the user picks one.
        public static Layout DefaultFor(string uiLanguage) => Find(uiLanguage) ?? English;

        // The main layout, then the second one when it is set and different.
        private static List<Layout> Build(AppConfig config)
        {
            Layout main = Find(config.KeyboardLayout) ?? DefaultFor(config.UiLanguage);
            var list = new List<Layout> { main };
            Layout second = Find(config.KeyboardLayout2);
            if (second == main)
            {
                second = null;   // the app language now gives the main layout the second one's
            }
            if (second == null && config.KeyboardLayout2 != "none" && main.QwertySecond)
            {
                second = English;
            }
            if (second != null)
            {
                list.Add(second);
            }
            return list;
        }
    }
}
