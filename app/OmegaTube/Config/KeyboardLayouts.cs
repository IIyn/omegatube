using System;
using System.Collections.Generic;
using System.IO;
using OmegaTube.Util;

namespace OmegaTube.Config
{
    // One keyboard layout: id (config), I18n key for Settings, language button cap, flat array of keys,
    // optional accent variants per key, symbols page (&123) and the letters-page cap to get back.
    public sealed class KeyboardLayout
    {
        public string Id, Name, Cap, Abc;
        public string[] Keys, Page;
        public Dictionary<string, string[]> Variants;
        public string PageCap = "&123";
        public int Order = 1000;

        public string PreviewText(int max = 9) => string.Join(" ", Keys, 0, Math.Min(max, Keys.Length));

        public string[] VariantsFor(string key) =>
            Variants != null && key != null && Variants.TryGetValue(key, out string[] v) && v.Length > 0 ? v : null;
    }

    // Registry and loader for on-screen keyboard layouts: built-in res/keyboards/*.json and an optional user
    // overlay in data/keyboards/*.json.
    public static class KeyboardLayouts
    {
        public const int Columns = 8;
        private const int MaxKeys = 90;
        private const int MaxJsonBytes = 256 << 10;

        // Built-in fallback if res/keyboards/ cannot be read.
        private static readonly string[] DefaultSymbols =
        {
            "1", "2", "3", "&", "#", "(", ")", "'",
            "4", "5", "6", "@", "!", "?", ":", ";",
            "7", "8", "9", ".", "-", "_", "\"", "*",
            "0", "/", "$", "%", "+", "=", "[", "]",
        };

        private static readonly KeyboardLayout FallbackEn = new KeyboardLayout
        {
            Id = "en",
            Order = 10,
            Name = "English",
            Cap = "EN",
            Abc = "ABC",
            Keys = new[]
            {
                "a", "b", "c", "d", "e", "f", "g", "h",
                "i", "j", "k", "l", "m", "n", "o", "p",
                "q", "r", "s", "t", "u", "v", "w", "x",
                "y", "z", "-", "'",
            },
            Page = DefaultSymbols,
        };

        public static KeyboardLayout[] All { get; private set; } = { FallbackEn };

        // The layouts turned on in Settings (ids, from AppConfig).
        public static List<string> Enabled = new List<string> { "en" };

        // The layout picked with the language key, for the whole session (shared by every Keyboard); null: first active.
        private static string selectedId;

        public static List<KeyboardLayout> Active
        {
            get
            {
                var on = new List<KeyboardLayout>();
                foreach (KeyboardLayout l in All)
                {
                    if (Enabled.Contains(l.Id))
                    {
                        on.Add(l);
                    }
                }
                if (on.Count == 0)
                {
                    on.Add(All[0]);
                }
                return on;
            }
        }

        public static KeyboardLayout Current
        {
            get
            {
                List<KeyboardLayout> on = Active;
                return on.Find(l => l.Id == selectedId) ?? on[0];
            }
        }

        // Cycles to the next enabled layout; returns true when the layout actually changed.
        public static bool CycleNext()
        {
            List<KeyboardLayout> on = Active;
            if (on.Count <= 1)
            {
                return false;
            }
            selectedId = on[(on.IndexOf(Current) + 1) % on.Count].Id;
            return true;
        }

        // Turns a layout on or off in Settings (refuses to disable the last active one).
        public static bool SetEnabled(KeyboardLayout layout, bool on)
        {
            List<KeyboardLayout> active = Active;
            if (!on && active.Count <= 1 && active.Contains(layout))
            {
                return false;
            }
            var ids = new List<string>();
            foreach (KeyboardLayout l in All)
            {
                if (l == layout ? on : active.Contains(l))
                {
                    ids.Add(l.Id);
                }
            }
            Enabled = ids;
            return true;
        }

        // Loads layouts from res/keyboards/ and optional data/keyboards/ (pages.json first so overlays apply).
        public static void Load(string resourceDir, string dataDir)
        {
            string resDir = !string.IsNullOrEmpty(resourceDir) ? Path.Combine(resourceDir, "keyboards") : null;
            string userDir = !string.IsNullOrEmpty(dataDir) ? Path.Combine(dataDir, "keyboards") : null;

            var pages = new Dictionary<string, string[]> { ["default"] = DefaultSymbols };
            LoadPages(resDir, pages);
            LoadPages(userDir, pages);

            var list = new List<KeyboardLayout>();
            LoadDir(resDir, pages, list, required: true);
            LoadDir(userDir, pages, list, required: false);

            if (list.Count == 0)
            {
                All = new[] { FallbackEn };
                return;
            }
            list.Sort((a, b) =>
            {
                int cmp = a.Order.CompareTo(b.Order);
                return cmp != 0 ? cmp : string.Compare(a.Id, b.Id, StringComparison.OrdinalIgnoreCase);
            });
            All = list.ToArray();
        }

        private static void LoadPages(string dir, Dictionary<string, string[]> pages)
        {
            if (dir == null)
            {
                return;
            }
            string path = Path.Combine(dir, "pages.json");
            if (!File.Exists(path))
            {
                return;
            }
            object root = ReadJson(path);
            Dictionary<string, object> raw = Json.Obj(root, "pages");
            if (raw == null)
            {
                return;
            }
            foreach (KeyValuePair<string, object> kv in raw)
            {
                string[] parsed = ParseKeyArray(kv.Value as List<object>);
                if (parsed != null)
                {
                    pages[kv.Key] = parsed;
                }
            }
        }

        private static void LoadDir(string dir, Dictionary<string, string[]> pages, List<KeyboardLayout> list, bool required)
        {
            if (dir == null)
            {
                return;
            }
            if (!Directory.Exists(dir))
            {
                if (required)
                {
                    Tizen.Log.Error("OmegaTube", "keyboards folder missing: " + dir);
                }
                return;
            }
            string[] files = Directory.GetFiles(dir, "*.json");
            Array.Sort(files, StringComparer.OrdinalIgnoreCase);
            foreach (string path in files)
            {
                if (string.Equals(Path.GetFileName(path), "pages.json", StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                object entry = ReadJson(path);
                if (entry != null)
                {
                    AddLayout(entry, pages, list, path);
                }
            }
        }

        private static object ReadJson(string path)
        {
            try
            {
                if (new FileInfo(path).Length > MaxJsonBytes)
                {
                    Tizen.Log.Error("OmegaTube", "keyboards: file too large: " + path);
                    return null;
                }
                return Json.Parse(File.ReadAllText(path));
            }
            catch (Exception e)
            {
                Tizen.Log.Error("OmegaTube", "keyboards: ignored " + path + ": " + e.Message);
                return null;
            }
        }

        private static void AddLayout(object entry, Dictionary<string, string[]> pages, List<KeyboardLayout> list, string path)
        {
            string id = Json.Str(entry, "id").Trim();
            string[] keys = ParseKeyArray(Json.Arr(entry, "keys"));
            if (id.Length == 0 || id.Length > 40 || keys == null)
            {
                Tizen.Log.Error("OmegaTube", "keyboards: skipped invalid layout '" + id + "' in " + path);
                return;
            }
            string[] page = ParseKeyArray(Json.Arr(entry, "page"));
            if (page == null)
            {
                string pageName = Json.Str(entry, "page", "default");
                if (!pages.TryGetValue(pageName, out page))
                {
                    page = pages["default"];
                }
            }
            bool hasOrder = entry is Dictionary<string, object> d && d.ContainsKey("order");
            int order = hasOrder ? (int)Json.Num(entry, "order", 1000) : 1000;
            int existing = list.FindIndex(l => l.Id == id);
            if (!hasOrder && existing >= 0)
            {
                order = list[existing].Order;
            }
            string name = Json.Str(entry, "name", id).Trim();
            var layout = new KeyboardLayout
            {
                Id = id,
                Order = order,
                Name = name.Length > 0 ? name : id,
                Cap = Json.Str(entry, "cap", id.ToUpperInvariant()),
                Abc = Json.Str(entry, "abc", "ABC"),
                PageCap = Json.Str(entry, "pageCap", "&123"),
                Keys = keys,
                Page = page,
                Variants = ParseVariants(Json.Obj(entry, "variants")),
            };
            if (existing >= 0)
            {
                list[existing] = layout;
            }
            else
            {
                list.Add(layout);
            }
        }

        private static Dictionary<string, string[]> ParseVariants(Dictionary<string, object> raw)
        {
            if (raw == null || raw.Count == 0)
            {
                return null;
            }
            var result = new Dictionary<string, string[]>(raw.Count);
            foreach (KeyValuePair<string, object> kv in raw)
            {
                string[] items = ParseKeyArray(kv.Value as List<object>);
                if (kv.Key.Length > 0 && kv.Key.Length <= 8 && items != null)
                {
                    result[kv.Key] = items;
                }
            }
            return result.Count > 0 ? result : null;
        }

        private static string[] ParseKeyArray(List<object> arr)
        {
            if (arr == null || arr.Count == 0 || arr.Count > MaxKeys)
            {
                return null;
            }
            var result = new List<string>(arr.Count);
            foreach (object o in arr)
            {
                if (o is string s && s.Length > 0 && s.Length <= 8)
                {
                    result.Add(s);
                }
            }
            return result.Count > 0 ? result.ToArray() : null;
        }
    }
}
