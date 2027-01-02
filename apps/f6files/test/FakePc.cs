// Checks Mtp.cs on a PC, without a phone: plays the PC of an MTP connection against it, with packets that end as they do on USB. Uses only a folder of its own in TEMP.
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using F6Files;

class Pipe : ILink
{
    // USB does not know where a message ends: only a packet shorter than 512 bytes ends a transfer
    public BlockingCollection<byte[]> ToPhone = new BlockingCollection<byte[]>(), ToPc = new BlockingCollection<byte[]>(), Events = new BlockingCollection<byte[]>();
    public int MaxPacket { get { return 512; } }
    public volatile bool Down;
    byte[] Take(BlockingCollection<byte[]> q, int ms) { byte[] b; if (!q.TryTake(out b, ms)) throw new LinkDown("no packet in " + ms + " ms"); if (b == null || Down) throw new LinkDown("down"); return b; }
    public int Read(byte[] buffer, int count) { if (count % 512 != 0) throw new Exception("the controller only takes whole packets"); int n = 0; while (n < count) { byte[] p = Take(ToPhone, 20000); if (n + p.Length > count) throw new Exception("babble: packet does not fit"); Array.Copy(p, 0, buffer, n, p.Length); n += p.Length; if (p.Length < 512) break; } return n; }
    // the real PC waits until everything it has sent is taken, the empty packet at the end too, and only then listens to the answer
    public void Write(byte[] b, int n, bool last) { byte[] left; if (ToPhone.Count > 0) { while (ToPhone.TryTake(out left)) { } throw new Exception("answered before the end mark was taken"); } Put(ToPc, b, n, last); }
    public void ReadEnd() { byte[] p; if (ToPhone.TryTake(out p, 20) && p.Length > 0) throw new Exception("data instead of the end mark"); }
    public void SendEvent(byte[] d) { Events.Add(d); }
    public static void Put(BlockingCollection<byte[]> q, byte[] b, int n, bool last) { int o = 0; while (o < n) { int k = Math.Min(512, n - o); byte[] p = new byte[k]; Array.Copy(b, o, p, 0, k); q.Add(p); o += k; } if (last && n % 512 == 0) q.Add(new byte[0]); }
    public byte[] ReadPc() { MemoryStream m = new MemoryStream(); while (true) { byte[] p; if (!ToPc.TryTake(out p, 20000)) throw new Exception("the phone does not answer"); m.Write(p, 0, p.Length); if (p.Length < 512) return m.ToArray(); } }
}

static partial class FakePc
{
    static Pipe pipe; static uint tid; static int bad, good;
    static void Check(bool ok, string what) { if (ok) good++; else { bad++; Console.WriteLine("WRONG  " + what); } }
    static byte[] Join(params byte[][] a) { return a.SelectMany(x => x).ToArray(); }
    static byte[] U16(int v) { return BitConverter.GetBytes((ushort)v); }
    static byte[] U32(uint v) { return BitConverter.GetBytes(v); }
    static byte[] Str(string s) { return s == "" ? new byte[1] : Join(new[] { (byte)(s.Length + 1) }, Encoding.Unicode.GetBytes(s), new byte[2]); }
    class Answer { public int Code; public uint[] Par; public byte[] Data; }

    // split: Windows sends the head of the data alone; joined: Linux sends it with the contents. zlp: with or without an end mark at a multiple of 512
    static Answer Ask(int code, byte[] data, bool split, bool zlp, bool unknown, params uint[] par)
    {
        tid++; byte[] c = Join(U32((uint)(12 + 4 * par.Length)), U16(1), U16(code), U32(tid), Join(par.Select(U32).ToArray())); Pipe.Put(pipe.ToPhone, c, c.Length, true);
        if (data != null) { byte[] h = Join(U32(unknown ? 0xffffffff : (uint)(12 + data.Length)), U16(2), U16(code), U32(tid)); if (split) { Pipe.Put(pipe.ToPhone, h, 12, true); if (data.Length > 0) Pipe.Put(pipe.ToPhone, data, data.Length, zlp); } else { byte[] b = Join(h, data); Pipe.Put(pipe.ToPhone, b, b.Length, zlp); } }
        Answer a = new Answer(); byte[] r = pipe.ReadPc();
        if (BitConverter.ToUInt16(r, 4) == 2) { uint n = BitConverter.ToUInt32(r, 0); Check(n == r.Length || n == 0xffffffff, code.ToString("X") + ": announced " + n + ", sent " + r.Length); a.Data = r.Skip(12).ToArray(); r = pipe.ReadPc(); }
        Check(BitConverter.ToUInt16(r, 4) == 3 && BitConverter.ToUInt32(r, 8) == tid, "answer to " + code.ToString("X")); a.Code = BitConverter.ToUInt16(r, 6); a.Par = Enumerable.Range(0, (r.Length - 12) / 4).Select(i => BitConverter.ToUInt32(r, 12 + 4 * i)).ToArray(); return a;
    }
    static Answer Ask(int code, params uint[] par) { return Ask(code, null, true, true, false, par); }
    static uint[] A32(byte[] b) { return Enumerable.Range(0, (int)BitConverter.ToUInt32(b, 0)).Select(i => BitConverter.ToUInt32(b, 4 + 4 * i)).ToArray(); }
    static string GetStr(byte[] b, int o) { int n = b[o]; return n == 0 ? "" : Encoding.Unicode.GetString(b, o + 1, 2 * n - 2); }
    static string NameOf(uint h) { Answer a = Ask(0x9803, h, 0xDC07); return a.Data == null ? "?" + a.Code.ToString("X") : GetStr(a.Data, 0); }
    static byte[] Info(string name, int format, uint size) { return Join(U32(0), U16(format), U16(0), U32(size), new byte[26], new byte[14], Str(name), Str(""), Str("20200102T030405"), Str("")); }
    static Dictionary<string, uint> Dir(uint store, uint parent) { return A32(Ask(0x1007, store, 0, parent).Data).ToDictionary(h => NameOf(h)); }

    // FakePc.exe [seconds of random requests] [seed]
    static int Main(string[] arg)
    {
        Server.LongPaths();
        string root = Path.Combine(Path.GetTempPath(), "f6files_test_" + Guid.NewGuid().ToString("N")), docs = root + @"\u\Documents", pics = root + @"\u\Pictures", c = root + @"\c"; foreach (string d in new[] { docs, pics, c + @"\Games\sub" }) Directory.CreateDirectory(d);
        int seconds = arg.Length > 0 ? int.Parse(arg[0]) : 5, seed = arg.Length > 1 ? int.Parse(arg[1]) : 1;
        AppDomain.CurrentDomain.UnhandledException += (o, e) => { Console.WriteLine("WRONG  the program would have ended: " + e.ExceptionObject.ToString().Split((char)10)[0]); Environment.Exit(1); };
        try { Test(root, docs, pics, c); Rough(root, docs, c, seconds, seed); } catch (Exception e) { bad++; Console.WriteLine("WRONG  " + e); } finally { Directory.Delete(root, true); }
        Console.WriteLine(good + " checks right, " + bad + " wrong"); return bad == 0 ? 0 : 1;
    }

    static void Test(string root, string docs, string pics, string c)
    {
        Random rnd = new Random(5); Func<int, byte[]> bytes = n => { byte[] b = new byte[n]; rnd.NextBytes(b); return b; }; string drive = Path.GetPathRoot(root);
        File.WriteAllText(docs + @"\hello.txt", "hello"); byte[] big = bytes(3000000); File.WriteAllBytes(c + @"\Games\big.bin", big); File.WriteAllBytes(c + @"\Games\empty.bin", new byte[0]); File.WriteAllBytes(c + @"\Games\exact.bin", bytes(512 * 100 - 12));
        File.WriteAllText(c + @"\hidden.sys", "x"); File.SetAttributes(c + @"\hidden.sys", FileAttributes.Hidden | FileAttributes.System);
        pipe = new Pipe(); Server s = new Server(pipe, new List<Store> { new Store { Id = 0x10001, Name = "My files", Drive = drive, Roots = { docs, pics } }, new Store { Id = 0x20001, Name = "Drive C", Drive = drive, Folder = c } });
        int asked = 0; s.SessionOpened = () => asked++; Exception end = null; Thread t = new Thread(() => { try { s.Run(); } catch (Exception e) { end = e; } }) { IsBackground = true }; t.Start();

        Answer a = Ask(0x1001); Check(a.Code == 0x2001 && BitConverter.ToUInt16(a.Data, 0) == 100, "device info"); Check(Ask(0x1004).Code == 0x2003, "storages without a session"); Check(Ask(0x1002, 1).Code == 0x2001 && asked == 1, "session"); Check(Ask(0x1002, 1).Code == 0x201E, "second session");
        // before the "Yes" on the phone nothing may be seen, by no question at all
        Check(A32(Ask(0x1004).Data).Length == 0, "storages before the permission"); Check(Ask(0x1005, 0x10001).Code != 0x2001, "storage info before the permission"); a = Ask(0x1007, 0xffffffff, 0, 0xffffffff); Check(a.Data == null || A32(a.Data).Length == 0, "files before the permission"); Check(Ask(0x1009, 1).Code != 0x2001, "file before the permission");
        a = Ask(0x9805, 0xffffffff, 0, 0xffffffff, 0, 1); Check(a.Data == null || BitConverter.ToUInt32(a.Data, 0) == 0, "properties before the permission"); a = Ask(0x100C, Info("x.txt", 0x3000, 3), true, true, false, 0x20001, 0xffffffff); Check(a.Code != 0x2001 && !File.Exists(c + @"\x.txt"), "sending before the permission");
        s.Allowed = true; for (int i = 0; i < 2; i++) { byte[] e; Check(pipe.Events.TryTake(out e, 1000) && BitConverter.ToUInt16(e, 6) == 0x4004, "news about a storage"); }
        Check(A32(Ask(0x1004).Data).SequenceEqual(new uint[] { 0x10001, 0x20001 }), "storages"); a = Ask(0x1005, 0x20001); Check(a.Code == 0x2001 && GetStr(a.Data, 26) == "Drive C", "storage info");

        Dictionary<string, uint> my = Dir(0x10001, 0xffffffff), dc = Dir(0x20001, 0xffffffff); Check(my.Keys.OrderBy(x => x).SequenceEqual(new[] { "Documents", "Pictures" }), "my files"); Check(dc.Keys.SequenceEqual(new[] { "Games" }), "drive C without system files: " + string.Join(",", dc.Keys));
        Dictionary<string, uint> g = Dir(0x20001, dc["Games"]); Check(g.Count == 4 && g.ContainsKey("sub"), "folder");
        foreach (string f in new[] { "big.bin", "empty.bin", "exact.bin" }) { a = Ask(0x1009, g[f]); Check(a.Code == 0x2001 && a.Data.SequenceEqual(File.ReadAllBytes(c + @"\Games\" + f)), "fetching " + f); }
        a = Ask(0x101B, g["big.bin"], 1000, 70000); Check(a.Code == 0x2001 && a.Par[0] == 70000 && a.Data.SequenceEqual(big.Skip(1000).Take(70000)), "part of a file"); a = Ask(0x1008, g["big.bin"]); Check(a.Code == 0x2001 && BitConverter.ToUInt32(a.Data, 8) == 3000000 && BitConverter.ToUInt32(a.Data, 38) == dc["Games"], "object info");
        a = Ask(0x9805, dc["Games"], 0, 0xffffffff, 0, 1); Check(a.Code == 0x2001 && BitConverter.ToUInt32(a.Data, 0) == 40, "property list"); a = Ask(0x9805, g["big.bin"], 0, 0xDC04, 0, 0); Check(a.Code == 0x2001 && BitConverter.ToUInt64(a.Data, 12) == 3000000, "one property"); foreach (uint p in new uint[] { 0xDC01, 0xDC02, 0xDC03, 0xDC04, 0xDC07, 0xDC08, 0xDC09, 0xDC0B, 0xDC41, 0xDC44 }) Check(Ask(0x9802, p, 0x3000).Code == 0x2001 && Ask(0x9803, g["big.bin"], p).Code == 0x2001, "property " + p.ToString("X"));

        // sending files: all sizes around the packet and buffer borders, in all the ways PCs do it
        int no = 0; foreach (int n in new[] { 0, 1, 499, 500, 501, 511, 512, 513, 1024, 65012, 65024, 65524, 65535, 65536, 65537, 66036, 66048, 131072, 200000 }) foreach (int way in new[] { 0, 1, 2, 3 })
        {
            bool split = (way & 1) == 0, zlp = (way & 2) == 0; byte[] d = bytes(n); string name = "f" + no++ + ".bin"; a = Ask(0x100C, Info(name, 0x3000, (uint)n), split, zlp, false, 0x20001, dc["Games"]); Check(a.Code == 0x2001 && a.Par.Length == 3, "announcing " + name);
            a = Ask(0x100D, d, split, zlp, false); Check(a.Code == 0x2001 && File.ReadAllBytes(c + @"\Games\" + name).SequenceEqual(d) && File.GetLastWriteTime(c + @"\Games\" + name).Year == 2020, "sending " + n + " bytes, way " + way + ": " + a.Code.ToString("X"));
            if (zlp) { name = "u" + no + ".bin"; Ask(0x100C, Info(name, 0x3000, 0xffffffff), split, true, false, 0x20001, dc["Games"]); if (n == 0) d = bytes(7); a = Ask(0x100D, d, split, true, true); Check(a.Code == 0x2001 && File.ReadAllBytes(c + @"\Games\" + name).SequenceEqual(d), "sending without a length, " + n + " bytes, way " + way); }
        }
        // names from the PC must not lead anywhere else, and nothing is overwritten
        foreach (string n in new[] { "..", @"..\x.txt", "a/b", @"C:\x.txt", "x:y", "", "dot." }) { a = Ask(0x100C, Info(n, 0x3000, 3), true, true, false, 0x20001, dc["Games"]); Check(a.Code != 0x2001, "name '" + n + "'"); a = Ask(0x9804, Str(n), true, true, false, g["empty.bin"], 0xDC07); Check(a.Code != 0x2001, "new name '" + n + "'"); }
        a = Ask(0x100C, Info("big.bin", 0x3000, 3), true, true, false, 0x20001, dc["Games"]); Check(a.Code != 0x2001 && new FileInfo(c + @"\Games\big.bin").Length == 3000000, "overwriting"); Check(Ask(0x100C, Info("x", 0x3000, 3), true, true, false, 0x10001, 0xffffffff).Code == 0x200D, "file beside the folders of my files"); Check(Ask(0x100D, bytes(5), true, true, false).Code == 0x2015, "contents without an announcement");
        Check(Ask(0x100B, my["Documents"]).Code == 0x200D && Directory.Exists(docs), "deleting Documents"); Check(Ask(0x9804, Str("D"), true, true, false, my["Documents"], 0xDC07).Code == 0x200D, "renaming Documents");
        // folders, renaming, moving, deleting
        a = Ask(0x100C, Info("new", 0x3001, 0), true, true, false, 0x20001, dc["Games"]); uint nf = a.Par[2]; Check(Directory.Exists(c + @"\Games\new"), "new folder"); Check(Ask(0x9804, Str("later"), true, true, false, nf, 0xDC07).Code == 0x2001 && Directory.Exists(c + @"\Games\later") && NameOf(nf) == "later", "renaming a folder");
        Check(Ask(0x1019, g["exact.bin"], 0x20001, nf).Code == 0x2001 && File.Exists(c + @"\Games\later\exact.bin") && Dir(0x20001, nf).ContainsKey("exact.bin"), "moving"); Check(Ask(0x100B, nf).Code == 0x2001 && !Directory.Exists(c + @"\Games\later") && Ask(0x1008, nf).Code == 0x2009, "deleting a folder");
        a = Ask(0x100C, Info("half.bin", 0x3000, 1000), true, true, false, 0x20001, dc["Games"]); Check(Ask(0x100D, bytes(400), true, true, false).Code == 0x2007 && !File.Exists(c + @"\Games\half.bin"), "a file that arrives incomplete"); Check(Ask(0x1234).Code == 0x2005, "unknown question");
        // news: something appears and vanishes on the phone
        byte[] ev; while (pipe.Events.TryTake(out ev, 300)) { } Dir(0x10001, my["Documents"]); File.WriteAllText(docs + @"\new.txt", "n"); bool added = false, gone = false; while (pipe.Events.TryTake(out ev, 1500)) if (BitConverter.ToUInt16(ev, 6) == 0x4002) added = NameOf(BitConverter.ToUInt32(ev, 12)) == "new.txt"; File.Delete(docs + @"\new.txt"); while (pipe.Events.TryTake(out ev, 1500)) gone |= BitConverter.ToUInt16(ev, 6) == 0x4003; Check(added, "news about a new file"); Check(gone, "news about a deleted file");
        // taking the permission back, and a cable that is pulled in the middle of a file
        Ask(0x100C, Info("cut.bin", 0x3000, 100000), true, true, false, 0x20001, dc["Games"]); byte[] h = Join(U32(100012), U16(2), U16(0x100D), U32(tid + 1)), cmd = Join(U32(12), U16(1), U16(0x100D), U32(tid + 1)); Pipe.Put(pipe.ToPhone, cmd, 12, true); Pipe.Put(pipe.ToPhone, h, 12, true); Pipe.Put(pipe.ToPhone, bytes(5120), 5120, false); Thread.Sleep(300); pipe.Down = true; pipe.ToPhone.Add(new byte[1]); t.Join(3000); s.Reset();
        Check(end is LinkDown, "end with the cable: " + end); Check(!File.Exists(c + @"\Games\cut.bin"), "half a file after pulling the cable");
        pipe.Down = false; while (pipe.ToPhone.TryTake(out ev)) { } while (pipe.ToPc.TryTake(out ev)) { } t = new Thread(() => { try { s.Run(); } catch (Exception) { } }) { IsBackground = true }; t.Start(); Check(Ask(0x1002, 1).Code == 0x2001 && A32(Ask(0x1004).Data).Length == 2, "new session"); s.Allowed = false; Check(A32(Ask(0x1004).Data).Length == 0 && Ask(0x1009, g["big.bin"]).Code == 0x2009, "permission taken back");
    }
}
