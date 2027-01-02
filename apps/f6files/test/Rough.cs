// Second part of the test: what goes wrong in daily life. Files that a virus scanner holds for a moment, paths longer than 260 characters, data nobody asked for, random requests.
// After every one of them phone and PC must still be in step: the next question gets its own answer.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using F6Files;

static partial class FakePc
{
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateDirectoryW(string p, IntPtr s);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateFileW(string p, uint access, uint share, IntPtr s, uint how, uint flags, IntPtr t);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool DeleteFileW(string p);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool RemoveDirectoryW(string p);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    static bool Make(string p) { IntPtr h = CreateFileW(@"\\?\" + p, 0x40000000, 0, IntPtr.Zero, 1, 0x80, IntPtr.Zero); if (h == new IntPtr(-1)) return false; CloseHandle(h); return true; }

    static bool InStep(string after) { Answer a = Ask(0x1001); bool ok = a.Code == 0x2001 && a.Data != null; Check(ok, "in step after " + after); return ok; }

    static void Rough(string root, string docs, string c, int seconds, int seed)
    {
        Random rnd = new Random(seed); Func<int, byte[]> bytes = n => { byte[] b = new byte[n]; rnd.NextBytes(b); return b; }; string drive = Path.GetPathRoot(root), games = c + @"\Games";
        pipe = new Pipe(); Server s = new Server(pipe, new List<Store> { new Store { Id = 0x10001, Name = "My files", Drive = drive, Roots = { docs } }, new Store { Id = 0x20001, Name = "Drive C", Drive = drive, Folder = c } });
        new Thread(() => { try { s.Run(); } catch (Exception e) { Console.WriteLine("WRONG  the phone's side ended: " + e.Message); bad++; } }) { IsBackground = true }.Start(); Ask(0x1002, 1); s.Allowed = true;
        uint dir = Dir(0x20001, 0xffffffff)["Games"]; Answer a;

        // a virus scanner or the search index holds the new file just when its contents come
        foreach (int hold in new[] { 300, 6000 })
        {
            string name = "held" + hold + ".bin"; byte[] d = bytes(200000); a = Ask(0x100C, Info(name, 0x3000, 200000), true, true, false, 0x20001, dir); Check(a.Code == 0x2001, "announcing " + name);
            FileStream f = new FileStream(games + "\\" + name, FileMode.Open, FileAccess.Read, FileShare.Read); Thread t = new Thread(() => { Thread.Sleep(hold); f.Dispose(); }); t.Start(); a = Ask(0x100D, d, true, true, false);
            if (hold < 1000) Check(a.Code == 0x2001 && File.ReadAllBytes(games + "\\" + name).SequenceEqual(d), "a file that was held for a moment: " + a.Code.ToString("X")); else Check(a.Code != 0x2001, "a file that stays held: " + a.Code.ToString("X"));
            InStep(name); t.Join();
        }
        // far more data than a name needs
        a = Ask(0x9804, bytes(3000000), true, true, false, dir, 0xDC07); Check(a.Code != 0x2001, "a name of 3 MB"); InStep("a name of 3 MB"); a = Ask(0x100C, bytes(3000000), false, true, false, 0x20001, dir); Check(a.Code != 0x2001, "an announcement of 3 MB"); InStep("an announcement of 3 MB");

        // paths longer than 260 characters: one such file must not hide its neighbours or end the program
        string deep = games + "\\" + new string('d', Math.Max(1, 235 - games.Length)), far = deep + "\\" + new string('n', 120) + ".txt", late = deep + "\\" + new string('m', 120) + ".txt", sub = deep + "\\" + new string('s', 60);
        bool made = CreateDirectoryW(@"\\?\" + deep, IntPtr.Zero) && Make(far) && Make(deep + @"\near.txt") && CreateDirectoryW(@"\\?\" + sub, IntPtr.Zero) && Make(sub + @"\inside.txt"); Check(made, "making the long paths");
        try
        {
            uint dh = Dir(0x20001, dir)[new string('d', Math.Max(1, 235 - games.Length))]; a = Ask(0x1007, 0x20001, 0, dh); Check(a.Code == 0x2001, "a folder with a long path in it: " + a.Code.ToString("X"));
            if (a.Code == 0x2001) { List<string> names = A32(a.Data).Select(NameOf).ToList(); Check(names.Contains("near.txt"), "the neighbour of a long path: " + names.Count + " names, " + string.Join(",", names.Select(x => x.Length > 12 ? x.Substring(0, 12) + "..." : x))); }
            a = Ask(0x9805, dh, 0, 0xffffffff, 0, 1); Check(a.Code == 0x2001, "property list of that folder: " + a.Code.ToString("X")); InStep("long paths");
            // a folder whose own path is too long: looking into it, making folders in it, files two levels further down
            uint sh = Dir(0x20001, dh)[new string('s', 60)]; Check(Dir(0x20001, sh).ContainsKey("inside.txt"), "looking into a folder with a long path"); a = Ask(0x100C, Info(new string('t', 60), 0x3001, 0), true, true, false, 0x20001, sh); Check(a.Code == 0x2001, "new folder in a long path: " + a.Code.ToString("X"));
            if (a.Code == 0x2001) { uint th = a.Par[2]; byte[] td = bytes(90000); a = Ask(0x100C, Info("two.bin", 0x3000, 90000), true, true, false, 0x20001, th); Check(a.Code == 0x2001 && Ask(0x100D, td, true, true, false).Code == 0x2001, "sending two levels further down"); Check(Dir(0x20001, sh).ContainsKey(new string('t', 60)) && Dir(0x20001, th).ContainsKey("two.bin"), "seeing it there"); a = Ask(0x1009, Dir(0x20001, th)["two.bin"]); Check(a.Data != null && a.Data.SequenceEqual(td), "fetching it"); a = Ask(0x9805, th, 0, 0xffffffff, 0, 1); Check(a.Code == 0x2001 && a.Data != null && BitConverter.ToUInt32(a.Data, 0) > 0, "its property list"); Check(Ask(0x100B, th).Code == 0x2001 && !Dir(0x20001, sh).ContainsKey(new string('t', 60)), "deleting that folder"); }
            // copying there and back, renaming and deleting
            string ln = new string((char)107, 120) + ".bin", rn = new string((char)114, 120) + ".bin"; byte[] ld = bytes(70000); a = Ask(0x100C, Info(ln, 0x3000, 70000), true, true, false, 0x20001, dh); Check(a.Code == 0x2001, "announcing a long path: " + a.Code.ToString("X"));
            if (a.Code == 0x2001) { uint lh = a.Par[2]; Check(Ask(0x100D, ld, true, true, false).Code == 0x2001, "sending to a long path"); a = Ask(0x1009, lh); Check(a.Code == 0x2001 && a.Data.SequenceEqual(ld), "fetching from a long path"); Check(Ask(0x9804, Str(rn), true, true, false, lh, 0xDC07).Code == 0x2001 && NameOf(lh) == rn, "renaming a long path"); Check(Ask(0x100B, lh).Code == 0x2001 && !Dir(0x20001, dh).ContainsKey(rn), "deleting a long path"); }
            Make(late); Thread.Sleep(1000); InStep("news about a long path"); byte[] ev; while (pipe.Events.TryTake(out ev, 100)) { }
            File.WriteAllText(deep + @"\after.txt", "x"); bool added = false; while (pipe.Events.TryTake(out ev, 1500)) added |= BitConverter.ToUInt16(ev, 6) == 0x4002; Check(added, "news after a long path");
        }
        finally { foreach (string p in new[] { far, late, deep + @"\near.txt", deep + @"\after.txt", sub + @"\inside.txt" }) DeleteFileW(@"\\?\" + p); RemoveDirectoryW(@"\\?\" + sub); RemoveDirectoryW(@"\\?\" + deep); }

        // random requests with right and wrong numbers
        int[] codes = { 0x1003, 0x1004, 0x1005, 0x1006, 0x1007, 0x1008, 0x1009, 0x100A, 0x100B, 0x100C, 0x100D, 0x1014, 0x1015, 0x1016, 0x1019, 0x101B, 0x9801, 0x9802, 0x9803, 0x9804, 0x9805, 0x1001, 0x1002 }; uint[] edge = { 0, 1, 0xffffffff, 0x10001, 0x20001, 0x7fffffff, 0x80000000, 0xDC07, 0xDC04, 0x3001 };
        List<uint> known = new List<uint>(); DateTime end = DateTime.UtcNow.AddSeconds(seconds); int asked = 0; Dictionary<int, int> answers = new Dictionary<int, int>();
        while (DateTime.UtcNow < end)
        {
            if (asked++ % 50 == 0) { Ask(0x1002, 1); if (!Directory.Exists(games)) Directory.CreateDirectory(games); for (int i = 0; i < 5; i++) File.WriteAllBytes(games + @"\r" + i + ".bin", bytes(rnd.Next(3000))); known.Clear(); foreach (uint st in new uint[] { 0x10001, 0x20001 }) { a = Ask(0x1007, st, 0, 0xffffffff); if (a.Data != null) foreach (uint h in A32(a.Data)) { known.Add(h); a = Ask(0x1007, st, 0, h); if (a.Data != null) known.AddRange(A32(a.Data)); } } }
            Func<uint> num = () => { int k = rnd.Next(10); return k < 5 && known.Count > 0 ? known[rnd.Next(known.Count)] : k < 9 ? edge[rnd.Next(edge.Length)] : (uint)rnd.Next(); };
            int code = codes[rnd.Next(codes.Length)]; bool sends = code == 0x100C || code == 0x100D || code == 0x1016 || code == 0x9804; byte[] data = null;
            if (sends) { int kind = rnd.Next(4); data = kind == 0 ? bytes(rnd.Next(1, 2000)) : code == 0x100C ? Info("q" + rnd.Next(30), rnd.Next(4) == 0 ? 0x3001 : 0x3000, (uint)rnd.Next(2000)) : code == 0x9804 ? Str("z" + rnd.Next(30)) : bytes(rnd.Next(1, 2000)); if (kind == 1) data[rnd.Next(data.Length)] ^= (byte)rnd.Next(256); }
            a = Ask(code, data, rnd.Next(2) == 0, true, false, Enumerable.Range(0, rnd.Next(6)).Select(x => num()).ToArray()); int v; answers.TryGetValue(a.Code, out v); answers[a.Code] = v + 1;
        }
        InStep("random requests"); if (seconds > 0) Console.WriteLine(asked + " random requests: " + string.Join(", ", answers.OrderByDescending(x => x.Value).Select(x => x.Key.ToString("X") + " " + x.Value)));
    }
}