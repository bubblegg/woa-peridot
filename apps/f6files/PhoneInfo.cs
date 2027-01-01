// Tells the installer window on the PC (tab "Update") what is installed here: as long as the files are shown, a small text in C:\Users\Public\F6WoA says which driver packages, which
// version of the project and which start image the phone has. Only versions, nothing personal. Every signed-in user may read all of it, no administrator rights needed.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace F6Files
{
    static class PhoneInfo
    {
        static readonly string Folder = Path.Combine(Environment.GetEnvironmentVariable("PUBLIC") ?? @"C:\Users\Public", "F6WoA"); static string last;

        /// <summary>The INF files that devices use. A newer package that only lies in the driver store (an update that stopped half-way) is not what the phone runs.</summary>
        static HashSet<string> Used()
        {
            HashSet<string> r = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Class")) foreach (string c in k.GetSubKeyNames())
                try { using (RegistryKey g = k.OpenSubKey(c)) foreach (string d in g.GetSubKeyNames()) if (d.Length == 4) try { using (RegistryKey i = g.OpenSubKey(d)) { string p = i.GetValue("InfPath") as string; if (p != null) r.Add(p); } } catch (System.Security.SecurityException) { } }
                catch (System.Security.SecurityException) { }
            return r;
        }
        /// <summary>The version of every package, by the name of its catalog (the name of the INF is another one in the store): the one in use, or for packages that no device names the newest one in the store.</summary>
        static SortedDictionary<string, Version> Drivers()
        {
            SortedDictionary<string, Version> r = new SortedDictionary<string, Version>(StringComparer.OrdinalIgnoreCase), use = new SortedDictionary<string, Version>(StringComparer.OrdinalIgnoreCase); HashSet<string> used = Used();
            foreach (string f in Directory.GetFiles(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "INF"), "oem*.inf"))
                try
                {
                    string t = File.ReadAllText(f, Encoding.Default); Match v = Regex.Match(t, @"(?im)^\s*DriverVer\s*=\s*[\d/]+\s*,\s*([\d.]+)"), c = Regex.Match(t, @"(?im)^\s*CatalogFile(?:\.\w+)?\s*=\s*""?([\w.\-]+)"); Version n, o;
                    if (!v.Success || !c.Success || !Version.TryParse(v.Groups[1].Value, out n)) continue; string k = c.Groups[1].Value.ToLowerInvariant(); if (!r.TryGetValue(k, out o) || n > o) r[k] = n; if (used.Contains(Path.GetFileName(f)) && (!use.TryGetValue(k, out o) || n > o)) use[k] = n;
                }
                catch (IOException) { } catch (UnauthorizedAccessException) { }
            foreach (KeyValuePair<string, Version> u in use) r[u.Key] = u.Value; return r;
        }
        static string Text(object o) { return "\"" + Regex.Replace(Convert.ToString(o, CultureInfo.InvariantCulture) ?? "", @"[^\w .,:()-]", " ") + "\""; }

        public static void Write()
        {
            try
            {
                StringBuilder s = new StringBuilder("{\"format\":1"); bool first = true;
                using (RegistryKey w = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion")) s.Append(",\"build\":").Append(Text(w == null ? null : w.GetValue("CurrentBuild")));
                using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\F6WoA")) foreach (string n in new[] { "Project", "Boot", "Stage", "Update", "Package" }) s.Append(",\"").Append(n.ToLowerInvariant()).Append("\":").Append(Text(k == null ? null : k.GetValue(n)));
                s.Append(",\"drivers\":{"); foreach (KeyValuePair<string, Version> d in Drivers()) { s.Append(first ? "" : ",").Append(Text(d.Key)).Append(":").Append(Text(d.Value)); first = false; }
                string t = s.Append("}}").ToString(); if (t == last) return;
                // always a multiple of 16 KB: the PC remembers the size of a file, a longer text would reach it cut off
                Directory.CreateDirectory(Folder); File.WriteAllText(Path.Combine(Folder, "phone.json"), t.PadRight((t.Length / 16384 + 1) * 16384), new UTF8Encoding(false)); last = t;
            }
            catch (IOException) { } catch (UnauthorizedAccessException) { } catch (System.Security.SecurityException) { }
        }
    }
}
