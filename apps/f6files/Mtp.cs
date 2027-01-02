// The phone's side of MTP ("File transfer" of Android phones): a PC sees the folders of this Windows in its Explorer, without any program on the PC.
// This file knows nothing about USB: it talks through ILink, so that test\FakePc.cs can check it on a PC. Specification: MTP 1.1 (usb.org).
// C# 5, because the compiler that every Windows brings along (csc.exe of .NET Framework 4) knows nothing newer.
using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

namespace F6Files
{
    /// <summary>The cable is out, or the PC has reset the connection.</summary>
    public class LinkDown : Exception { public LinkDown(string m) : base(m) { } }
    /// <summary>The PC has cancelled the running transfer.</summary>
    public class Cancelled : Exception { }

    public interface ILink
    {
        int MaxPacket { get; }
        int Read(byte[] buffer, int count);                 // one transfer from the PC: ends when count is reached or with a short packet
        void Write(byte[] buffer, int count, bool last);    // last: also mark the end when count is a multiple of the packet size
        void ReadEnd();                                     // takes the empty packet that ends a transfer of whole packets, if one comes
        void SendEvent(byte[] data);                        // never waits
    }

    public class Store
    {
        public uint Id; public string Name, Drive;
        public List<string> Roots = new List<string>();     // several folders shown side by side (My files) ...
        public string Folder;                               // ... or the contents of one folder (drive C)
    }

    class W                                                 // builds a data set
    {
        readonly MemoryStream m = new MemoryStream();
        public W U8(byte v) { m.WriteByte(v); return this; }
        public W U16(int v) { m.WriteByte((byte)v); m.WriteByte((byte)(v >> 8)); return this; }
        public W U32(uint v) { return U16((int)(v & 0xffff)).U16((int)(v >> 16)); }
        public W U64(ulong v) { return U32((uint)v).U32((uint)(v >> 32)); }
        public W Bytes(byte[] b) { m.Write(b, 0, b.Length); return this; }
        public W Str(string s)
        {
            if (string.IsNullOrEmpty(s)) return U8(0);
            if (s.Length > 254) s = s.Substring(0, 254);
            U8((byte)(s.Length + 1)); return Bytes(Encoding.Unicode.GetBytes(s)).U16(0);
        }
        public W A16(params int[] a) { U32((uint)a.Length); foreach (int x in a) U16(x); return this; }
        public W A32(ICollection<uint> a) { U32((uint)a.Count); foreach (uint x in a) U32(x); return this; }
        public byte[] Done() { return m.ToArray(); }
    }

    class R                                                 // reads a data set
    {
        readonly byte[] b; int p;
        public R(byte[] data) { b = data; }
        void Need(int n) { if (p + n > b.Length) throw new InvalidDataException(); }
        public int U8() { Need(1); return b[p++]; }
        public int U16() { Need(2); p += 2; return BitConverter.ToUInt16(b, p - 2); }
        public uint U32() { Need(4); p += 4; return BitConverter.ToUInt32(b, p - 4); }
        public void Skip(int n) { Need(n); p += n; }
        public string Str() { int n = U8(); if (n == 0) return ""; Need(2 * n); string s = Encoding.Unicode.GetString(b, p, 2 * n); p += 2 * n; int z = s.IndexOf('\0'); return z < 0 ? s : s.Substring(0, z); }
    }

    public class Server
    {
        const int OK = 0x2001, General = 0x2002, NoSession = 0x2003, NoOperation = 0x2005, Incomplete = 0x2007, BadStorage = 0x2008, BadHandle = 0x2009,
                  NoDeviceProp = 0x200A, Full = 0x200C, Protected = 0x200D, Denied = 0x200F, NoThumb = 0x2010, BadParent = 0x201A, BadParameter = 0x201D,
                  AlreadyOpen = 0x201E, WasCancelled = 0x201F, NoObjectProp = 0xA80A, BadPropValue = 0xA803, NoGroup = 0xA807, NoDepth = 0xA808, NoInfo = 0x2015;
        const uint All = 0xffffffff;
        const int Chunk = 32768;                            // more than 64 KB in one transfer to the PC never ends (seen on the phone)

        class Item { public uint Id, Parent; public Store Store; public string Path; public bool Root; }
        class Stop : Exception { public int Code; public Stop(int c) { Code = c; } }

        /// <summary>To be called before anything else touches a file: without it .NET refuses every path longer than 260 characters, as for programs from 2010.</summary>
        public static void LongPaths() { AppContext.SetSwitch("Switch.System.IO.UseLegacyPathHandling", false); AppContext.SetSwitch("Switch.System.IO.BlockLongPaths", false); }
        // Windows takes long paths only in this form
        static string Long(string p) { return p.Length < 240 || p.StartsWith(@"\\") ? p : @"\\?\" + p; }
        static bool IsDir(string p) { return Directory.Exists(Long(p)); }
        static bool IsFile(string p) { return File.Exists(Long(p)); }

        readonly ILink link; readonly List<Store> stores; readonly object gate = new object();
        readonly Dictionary<uint, Item> items = new Dictionary<uint, Item>(); readonly Dictionary<string, Item> byPath = new Dictionary<string, Item>(StringComparer.OrdinalIgnoreCase);
        readonly Dictionary<string, FileSystemWatcher> watch = new Dictionary<string, FileSystemWatcher>(StringComparer.OrdinalIgnoreCase);
        volatile int requests; uint nextId = 1; bool open, allowed; Item pending; uint pendingSize; DateTime pendingTime; uint[] par = new uint[5]; uint transaction;

        public string DeviceName = "Poco F6", Serial = "F6WOA0001", Version = "1.0";
        public Func<int> Battery = () => 100;
        public Action<string> Received = p => { };          // a file from the PC is here completely
        public Action SessionOpened = () => { };            // the PC wants to look: time to ask on the phone
        public Action<string> Log = s => { };
        public Action<string> Trace;                        // only for looking for a fault: every request and its answer, without names
        public volatile bool Busy;                          // for the status question of the PC

        public Server(ILink l, List<Store> s) { link = l; stores = s; }

        /// <summary>Until this is set, the PC sees a phone without any storage.</summary>
        public bool Allowed
        {
            get { return allowed; }
            set { lock (gate) { if (allowed == value) return; allowed = value; foreach (Store s in stores) Event(value ? 0x4004 : 0x4005, s.Id); if (!value) Forget(); else { int seen = requests; ThreadPool.QueueUserWorkItem(o => { Thread.Sleep(1500); if (allowed && requests == seen) Event(0x400B, 0); }); } } }      // no reaction: ask for a new session
        }

        // ---------------------------------------------------------------- main loop: returns only by an exception
        public void Run()
        {
            byte[] c = new byte[link.MaxPacket];
            while (true)
            {
                int n = link.Read(c, c.Length); if (n == 0) continue;      // the end mark of the transfer before
                if (n < 12 || BitConverter.ToUInt16(c, 4) != 1) { Log("not a command: " + n + " bytes"); continue; }
                requests++; int code = BitConverter.ToUInt16(c, 6); transaction = BitConverter.ToUInt32(c, 8);
                for (int i = 0; i < 5; i++) par[i] = 16 + 4 * i <= n ? BitConverter.ToUInt32(c, 12 + 4 * i) : 0;
                uint[] answer = new uint[0]; int r;
                if (Trace != null) Trace("> " + code.ToString("X4") + " " + par[0].ToString("X") + " " + par[1].ToString("X"));
                try { r = Do(code, out answer); }
                catch (LinkDown) { throw; }
                catch (Cancelled) { r = WasCancelled; }
                catch (Stop e) { r = e.Code; }
                catch (UnauthorizedAccessException) { r = Denied; }
                catch (FileNotFoundException) { r = BadHandle; }
                catch (DirectoryNotFoundException) { r = BadHandle; }
                catch (IOException e) { r = (e.HResult & 0xffff) == 112 ? Full : (e.HResult & 0xffff) == 32 ? Denied : General; Log(code.ToString("X4") + ": " + e.GetType().Name + " " + (e.HResult & 0xffff)); }
                catch (Exception e) { r = General; Log(code.ToString("X4") + ": " + e.GetType().Name); }
                if (r != OK) Log(code.ToString("X4") + " -> " + r.ToString("X4"));
                W w = new W().U32((uint)(12 + 4 * (r == OK ? answer.Length : 0))).U16(3).U16(r).U32(transaction); if (r == OK) foreach (uint a in answer) w.U32(a);
                if (Trace != null) Trace("< " + r.ToString("X4")); byte[] b = w.Done(); link.Write(b, b.Length, true); Busy = false;
            }
        }

        int Do(int code, out uint[] answer)
        {
            answer = new uint[0];
            if (code == 0x1001) { Data(code, DeviceInfo()); return OK; }
            if (code == 0x1002) { if (open) return AlreadyOpen; if (par[0] == 0) return BadParameter; open = true; SessionOpened(); return OK; }
            bool incoming = code == 0x100C || code == 0x100D || code == 0x1016 || code == 0x9804;
            if (!open) { if (incoming) Drain(); return NoSession; }
            if (!allowed && (code == 0x1006 || code == 0x1007) && par[0] != All) return BadStorage;      // not "empty": the PC would remember that
            switch (code)
            {
                case 0x1003: Reset(); return OK;
                case 0x1004: Data(code, new W().A32(allowed ? stores.ConvertAll(s => s.Id) : new List<uint>()).Done()); return OK;
                case 0x1005: Data(code, StorageInfo(GetStore(par[0]))); return OK;
                case 0x1006: answer = new[] { (uint)List(par[0], par[2], par[1]).Count }; return OK;
                case 0x1007: Data(code, new W().A32(List(par[0], par[2], par[1]).ConvertAll(i => i.Id)).Done()); return OK;
                case 0x1008: Data(code, ObjectInfo(Get(par[0]))); return OK;
                case 0x1009: SendFile(Get(par[0]), 0, long.MaxValue); return OK;
                case 0x100A: return NoThumb;
                case 0x100B: Delete(Get(par[0])); return OK;
                case 0x100C: answer = ReceiveInfo(ReadData()); return OK;
                case 0x100D: ReceiveFile(); return OK;
                case 0x1014: Data(code, DevicePropDesc((int)par[0])); return OK;
                case 0x1015: { W w = new W(); DeviceProp(w, (int)par[0]); Data(code, w.Done()); return OK; }
                case 0x1016: Drain(); return Denied;
                case 0x1019: Move(Get(par[0]), par[1], par[2]); return OK;
                case 0x101B: answer = new[] { (uint)SendFile(Get(par[0]), par[1], par[2]) }; return OK;
                case 0x9801: Data(code, new W().A16(ObjectProps).Done()); return OK;
                case 0x9802: Data(code, ObjectPropDesc((int)par[0])); return OK;
                case 0x9803: { W w = new W(); ObjectProp(w, Get(par[0]), (int)par[1]); Data(code, w.Done()); return OK; }
                case 0x9804: { byte[] d = ReadData(); Item i = Get(par[0]); if (par[1] != 0xDC07) return Array.IndexOf(ObjectProps, (int)par[1]) < 0 ? NoObjectProp : Denied; Rename(i, new R(d).Str()); return OK; }
                case 0x9805: Data(code, PropList()); return OK;
                default: return NoOperation;
            }
        }

        /// <summary>Device reset: a PC that has talked to an earlier start of this program opens a new session at once instead of showing what it remembers.</summary>
        public void Fresh() { Event(0x400B, 0); }
        public void Reset()
        {
            Busy = false; lock (gate) { open = false; DropPending(); Forget(); }          // still "busy" after a transfer that broke off: the PC would wait for ever
        }
        void Forget() { foreach (FileSystemWatcher f in watch.Values) StopWatch(f); watch.Clear(); items.Clear(); byPath.Clear(); }

        // ---------------------------------------------------------------- transfers
        byte[] Head(uint total, int type, int code) { return new W().U32(total).U16(type).U16(code).U32(transaction).Done(); }

        void Data(int code, byte[] d)
        {
            byte[] h = Head((uint)(12 + d.Length), 2, code), b = new byte[Chunk]; int fill = 12, p = 0; Array.Copy(h, b, 12);
            do { int n = Math.Min(Chunk - fill, d.Length - p); Array.Copy(d, p, b, fill, n); p += n; link.Write(b, fill + n, p == d.Length); fill = 0; } while (p < d.Length);
        }

        // Reads the data phase: calls take() for every piece. Returns false when fewer bytes came than announced
        bool Receive(Action<byte[], int, int> take)
        {
            byte[] f = new byte[link.MaxPacket]; int n; do n = link.Read(f, f.Length); while (n == 0);
            if (n < 12 || BitConverter.ToUInt16(f, 4) != 2) throw new Stop(General);
            uint total = BitConverter.ToUInt32(f, 0); bool unknown = total == All; long left = unknown ? long.MaxValue : (long)total - n; take(f, 12, n - 12); int last = n;
            // Windows sends the 12 bytes of the head alone and the contents as a transfer of its own, so a short packet ends the data only after the head
            bool ended = unknown && n < f.Length && n > 12; byte[] b = new byte[65536];
            while (left > 0 && !ended)
            {
                // always whole packets, the controller takes nothing else. Never one more than the rest needs: without an end mark that one would never come
                int want = (int)Math.Min(b.Length, left), packet = link.MaxPacket; want = Math.Min(b.Length, (want + packet - 1) / packet * packet); n = link.Read(b, want); if (n == 0 && !unknown) continue; if (n > left) throw new Stop(General);
                take(b, 0, n); last = n; if (!unknown) left -= n; else ended = n < want;
            }
            // ends exactly with a whole packet: now the PC sends an empty one and does not listen to our answer before that is taken
            if (!unknown && last % link.MaxPacket == 0) link.ReadEnd();
            return unknown || left == 0;
        }
        // too much is still read to its end, otherwise the PC and we are out of step
        byte[] ReadData() { MemoryStream m = new MemoryStream(); bool much = false; Receive((b, o, n) => { if (m.Length + n > 1 << 20) much = true; else m.Write(b, o, n); }); if (much) throw new Stop(General); return m.ToArray(); }
        void Drain() { Receive((b, o, n) => { }); }

        long SendFile(Item i, long from, long max)
        {
            if (IsDir(i.Path)) throw new Stop(BadHandle);
            using (FileStream f = new FileStream(Long(i.Path), FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1 << 20, FileOptions.SequentialScan))
            {
                long size = f.Length, n = Math.Max(0, Math.Min(max, size - from)); f.Position = Math.Min(from, size); bool whole = max == long.MaxValue;
                byte[] b = new byte[Chunk]; Array.Copy(Head(n + 12 > All - 1 ? All : (uint)(n + 12), 2, whole ? 0x1009 : 0x101B), b, 12); int fill = 12; long left = n; bool shrank = false; Busy = true;
                do
                {
                    int want = (int)Math.Min(Chunk - fill, left), got = 0;
                    while (got < want && !shrank) { int k = f.Read(b, fill + got, want - got); if (k <= 0) shrank = true; else got += k; }
                    if (shrank) Array.Clear(b, fill + got, want - got);        // the file became shorter: keep the announced length
                    left -= want; link.Write(b, fill + want, left == 0); fill = 0;
                } while (left > 0);
                if (shrank) throw new Stop(Incomplete);
                return n;
            }
        }

        uint[] ReceiveInfo(byte[] d)
        {
            Store s = GetStore(par[0] == 0 ? stores[0].Id : par[0]); R r = new R(d); r.Skip(4); int format = r.U16(); r.Skip(2); uint size = r.U32(); r.Skip(26); r.Skip(14); string name = r.Str(); r.Str(); string time = r.Str();
            Item p = par[1] == 0 || par[1] == All ? null : Get(par[1]); string dir = p != null ? p.Path : s.Folder;
            if (dir == null) throw new Stop(Protected);                          // "My files" itself is only a list of folders
            if (p != null && p.Store != s || !IsDir(dir)) throw new Stop(BadParent);
            string path = Path.Combine(dir, GoodName(name)); if (IsFile(path) || IsDir(path)) throw new Stop(Denied);   // never overwrite: the PC asks and deletes the old one first
            if (size != All && size > new DriveInfo(s.Drive).AvailableFreeSpace) throw new Stop(Full);
            lock (gate)
            {
                DropPending(); Item i;
                if (format == 0x3001) { i = Add(path, p, s); try { Directory.CreateDirectory(Long(path)); } catch { Remove(i); throw; } }
                else { i = Add(path, p, s); try { new FileStream(Long(path), FileMode.CreateNew).Dispose(); } catch { Remove(i); throw; } pending = i; pendingSize = size; pendingTime = ParseTime(time); }
                return new[] { s.Id, p == null ? All : p.Id, i.Id };
            }
        }

        void ReceiveFile()
        {
            Item i = pending; if (i == null) { Drain(); throw new Stop(NoInfo); }
            bool good = false; Exception bad = null; long got = 0; Busy = true; FileStream f = null;
            try
            {
                try { f = OpenNew(i.Path); if (pendingSize != All) f.SetLength(pendingSize); f.Position = 0; } catch (IOException e) { bad = e; } catch (UnauthorizedAccessException e) { bad = e; }
                using (f)
                {
                    // after an error, also one while opening, the rest is still read, otherwise the PC and we are out of step
                    good = Receive((b, o, n) => { got += n; if (bad == null) try { f.Write(b, o, n); } catch (IOException e) { bad = e; } }) && bad == null && (pendingSize == All || got == pendingSize);
                    if (good) f.SetLength(got);
                }
                if (good && pendingTime != DateTime.MinValue) try { File.SetLastWriteTime(Long(i.Path), pendingTime); } catch (IOException) { }
            }
            finally { if (good) pending = null; else lock (gate) DropPending(); }
            if (bad != null) throw bad; if (!good) throw new Stop(Incomplete); Received(i.Path);
        }

        // a virus scanner or the search index may hold a new file for a moment
        static FileStream OpenNew(string path)
        {
            for (int k = 0; ; k++) try { return new FileStream(Long(path), FileMode.Open, FileAccess.Write, FileShare.None, 1 << 20); } catch (IOException e) { if ((e.HResult & 0xffff) != 32 || k == 30) throw; Thread.Sleep(100); }
        }

        // a file that was announced but never arrived completely
        void DropPending() { if (pending == null) return; Item i = pending; pending = null; Remove(i); try { File.Delete(Long(i.Path)); } catch (IOException) { } catch (UnauthorizedAccessException) { } }

        // ---------------------------------------------------------------- objects
        Store GetStore(uint id) { Store s = allowed ? stores.Find(x => x.Id == id) : null; if (s == null) throw new Stop(BadStorage); return s; }
        Item Get(uint id) { lock (gate) { Item i; if (!allowed || !items.TryGetValue(id, out i)) throw new Stop(BadHandle); return i; } }
        Item Add(string path, Item parent, Store s)
        {
            lock (gate)
            {
                Item i; string key = s.Id + "|" + path; if (byPath.TryGetValue(key, out i)) return i;
                i = new Item { Id = nextId++, Parent = parent == null ? 0 : parent.Id, Path = path, Store = s, Root = parent == null && s.Folder == null }; items[i.Id] = i; byPath[key] = i; return i;
            }
        }
        void Remove(Item i)
        {
            lock (gate)
            {
                string k = i.Store.Id + "|" + i.Path; foreach (KeyValuePair<string, Item> x in new List<KeyValuePair<string, Item>>(byPath)) if (x.Key.Equals(k, StringComparison.OrdinalIgnoreCase) || x.Key.StartsWith(k + "\\", StringComparison.OrdinalIgnoreCase)) { byPath.Remove(x.Key); items.Remove(x.Value.Id); }
                foreach (string w in new List<string>(watch.Keys)) if (w.Equals(k, StringComparison.OrdinalIgnoreCase) || w.StartsWith(k + "\\", StringComparison.OrdinalIgnoreCase)) { StopWatch(watch[w]); watch.Remove(w); }
            }
        }

        static bool Shown(FileSystemInfo f)
        {
            FileAttributes a = f.Attributes; if ((a & FileAttributes.Hidden) != 0 && (a & FileAttributes.System) != 0) return false;
            return !((a & FileAttributes.Directory) != 0 && (a & FileAttributes.ReparsePoint) != 0) && f.Name.Length < 255;     // links to folders could lead round in circles
        }

        List<Item> Children(Item p, Store s)
        {
            List<Item> l = new List<Item>(); string dir = p != null ? p.Path : s.Folder;
            if (dir == null) { foreach (string r in s.Roots) if (Directory.Exists(r)) l.Add(Add(r, null, s)); return l; }
            Watch(dir, p, s);
            try { foreach (FileSystemInfo f in new DirectoryInfo(Long(dir)).EnumerateFileSystemInfos()) if (Shown(f)) l.Add(Add(Path.Combine(dir, f.Name), p, s)); }
            catch (UnauthorizedAccessException) { }                               // folders the user may not open look empty
            return l;
        }

        List<Item> List(uint store, uint parent, uint format)
        {
            List<Item> l = new List<Item>(); if (!allowed) return l;
            if (parent != 0 && parent != All) { Item p = Get(parent); if (!IsDir(p.Path)) throw new Stop(BadParent); l = Children(p, p.Store); }
            else foreach (Store s in store == All ? stores : new List<Store> { GetStore(store) }) l.AddRange(Children(null, s));
            if (format != 0 && format != All) l.RemoveAll(i => Format(i.Path, IsDir(i.Path)) != format);
            return l;
        }

        static string GoodName(string n)
        {
            if (string.IsNullOrEmpty(n) || n == "." || n == ".." || n.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 || n != n.TrimEnd(' ', '.')) throw new Stop(BadPropValue);
            return n;
        }
        void Delete(Item i)
        {
            if (i.Root) throw new Stop(Protected);
            if (IsDir(i.Path)) Directory.Delete(Long(i.Path), true); else File.Delete(Long(i.Path)); Remove(i);
        }
        void Rename(Item i, string name)
        {
            if (i.Root) throw new Stop(Protected); Relocate(i, Path.Combine(Path.GetDirectoryName(i.Path), GoodName(name)), i.Parent, i.Store);
        }
        void Move(Item i, uint store, uint parent)
        {
            if (i.Root) throw new Stop(Protected); Store s = GetStore(store); Item p = parent == 0 || parent == All ? null : Get(parent); string dir = p != null ? p.Path : s.Folder;
            if (dir == null || !IsDir(dir)) throw new Stop(BadParent); Relocate(i, Path.Combine(dir, Path.GetFileName(i.Path)), p == null ? 0 : p.Id, s);
        }
        void Relocate(Item i, string to, uint parent, Store s)
        {
            if (IsDir(i.Path)) Directory.Move(Long(i.Path), Long(to)); else File.Move(Long(i.Path), Long(to));
            lock (gate) { uint id = i.Id; Remove(i); Item n = new Item { Id = id, Parent = parent, Path = to, Store = s }; items[id] = n; byPath[s.Id + "|" + to] = n; }
        }

        // ---------------------------------------------------------------- news for the PC: files that appear, change or vanish in folders it has looked at
        void Watch(string dir, Item p, Store s)
        {
            string k = s.Id + "|" + dir; lock (gate) if (watch.ContainsKey(k) || watch.Count >= 100) return;
            try
            {
                FileSystemWatcher f = new FileSystemWatcher(Long(dir)) { NotifyFilter = NotifyFilters.FileName | NotifyFilters.DirectoryName | NotifyFilters.Size };
                f.Created += (o, e) => News(dir, e.Name, n => { if (byPath.ContainsKey(s.Id + "|" + n)) return; FileSystemInfo x = IsDir(n) ? (FileSystemInfo)new DirectoryInfo(Long(n)) : new FileInfo(Long(n)); if (x.Exists && Shown(x)) Event(0x4002, Add(n, p, s).Id); });
                f.Deleted += (o, e) => News(dir, e.Name, n => Gone(s, n));
                f.Renamed += (o, e) => News(dir, e.Name, n => { if (byPath.ContainsKey(s.Id + "|" + n)) return; if (e.OldName != null) Gone(s, Path.Combine(dir, e.OldName)); Event(0x4002, Add(n, p, s).Id); });
                f.Changed += (o, e) => News(dir, e.Name, n => { Item i; if (byPath.TryGetValue(s.Id + "|" + n, out i) && i != pending && IsFile(i.Path)) Event(0x4007, i.Id); });
                f.EnableRaisingEvents = true; lock (gate) watch[k] = f;
            }
            catch (ArgumentException) { } catch (IOException) { }                  // folders that may not be watched
            catch (NotSupportedException) { }                                      // .NET does not watch a folder in the long form of a path. The PC sees it all the same, only without news
        }
        // on a thread of .NET: an error that nobody catches there would end the whole program
        void News(string dir, string name, Action<string> what)
        {
            if (name == null) return; lock (gate) try { what(Path.Combine(dir, name)); } catch (IOException) { } catch (UnauthorizedAccessException) { } catch (ArgumentException) { } catch (NotSupportedException) { }
        }
        // Never stop one here directly: .NET holds a lock of its own while it tells us news, and wants the same lock for stopping. With ours in the hand both wait for ever.
        // With its lock, because it switches itself off when its folder vanishes: both at the same moment end in an exception inside .NET
        static void StopWatch(FileSystemWatcher f) { ThreadPool.QueueUserWorkItem(o => { lock (f) f.Dispose(); }); }
        void Gone(Store s, string path) { lock (gate) { Item i; if (!byPath.TryGetValue(s.Id + "|" + path, out i) || IsFile(path) || IsDir(path)) return; Remove(i); Event(0x4003, i.Id); } }
        void Event(int code, uint p) { link.SendEvent(new W().U32(16).U16(4).U16(code).U32(All).U32(p).Done()); }

        // ---------------------------------------------------------------- data sets
        static readonly int[] Operations = { 0x1001, 0x1002, 0x1003, 0x1004, 0x1005, 0x1006, 0x1007, 0x1008, 0x1009, 0x100B, 0x100C, 0x100D, 0x1014, 0x1015, 0x1019, 0x101B, 0x9801, 0x9802, 0x9803, 0x9804, 0x9805 };
        static readonly int[] ObjectProps = { 0xDC01, 0xDC02, 0xDC03, 0xDC04, 0xDC07, 0xDC08, 0xDC09, 0xDC0B, 0xDC41, 0xDC44 };
        static readonly Dictionary<string, int> Formats = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase) {
            { ".txt", 0x3004 }, { ".htm", 0x3005 }, { ".html", 0x3005 }, { ".wav", 0x3008 }, { ".mp3", 0x3009 }, { ".avi", 0x300A }, { ".jpg", 0x3801 }, { ".jpeg", 0x3801 }, { ".bmp", 0x3804 }, { ".gif", 0x3807 },
            { ".png", 0x380B }, { ".tif", 0x380D }, { ".tiff", 0x380D }, { ".wma", 0xB901 }, { ".aac", 0xB903 }, { ".flac", 0xB906 }, { ".wmv", 0xB981 }, { ".mp4", 0xB982 }, { ".xml", 0xBA82 } };
        static int Format(string path, bool dir) { int f; return dir ? 0x3001 : Formats.TryGetValue(Path.GetExtension(path), out f) ? f : 0x3000; }

        byte[] DeviceInfo()
        {
            List<int> f = new List<int> { 0x3000, 0x3001 }; foreach (int x in Formats.Values) if (!f.Contains(x)) f.Add(x);
            return new W().U16(100).U32(6).U16(100).Str("microsoft.com: 1.0; android.com: 1.0;").U16(0).A16(Operations).A16(0x4002, 0x4003, 0x4004, 0x4005, 0x4007).A16(0xD402, 0x5001).A16().A16(f.ToArray())
                .Str("Xiaomi").Str(DeviceName).Str(Version).Str(Serial).Done();
        }
        byte[] StorageInfo(Store s)
        {
            DriveInfo d = new DriveInfo(s.Drive); return new W().U16(3).U16(2).U16(0).U64((ulong)d.TotalSize).U64((ulong)d.AvailableFreeSpace).U32(All).Str(s.Name).Str(s.Name).Done();
        }
        void DeviceProp(W w, int p)
        {
            if (p == 0xD402) w.Str(DeviceName); else if (p == 0x5001) w.U8((byte)Math.Max(0, Math.Min(100, Battery()))); else throw new Stop(NoDeviceProp);
        }
        byte[] DevicePropDesc(int p)
        {
            W w = new W(); if (p == 0xD402) return w.U16(p).U16(0xffff).U8(0).Str(DeviceName).Str(DeviceName).U8(0).Done();
            if (p != 0x5001) throw new Stop(NoDeviceProp); w.U16(p).U16(2).U8(0).U8(0); DeviceProp(w, p); return w.U8(1).U8(0).U8(100).U8(1).Done();
        }
        static string Time(DateTime t) { return t.ToString("yyyyMMdd'T'HHmmss", System.Globalization.CultureInfo.InvariantCulture); }
        static DateTime ParseTime(string s)
        {
            DateTime t; return s.Length >= 15 && DateTime.TryParseExact(s.Substring(0, 15), "yyyyMMdd'T'HHmmss", System.Globalization.CultureInfo.InvariantCulture, System.Globalization.DateTimeStyles.None, out t) && t.Year > 1980 ? t : DateTime.MinValue;
        }
        static FileSystemInfo Info(Item i)
        {
            FileSystemInfo f = IsDir(i.Path) ? (FileSystemInfo)new DirectoryInfo(Long(i.Path)) : new FileInfo(Long(i.Path)); if (!f.Exists) throw new Stop(BadHandle); return f;
        }
        static ulong Size(FileSystemInfo f) { FileInfo x = f as FileInfo; return x == null ? 0 : (ulong)x.Length; }

        byte[] ObjectInfo(Item i)
        {
            FileSystemInfo f = Info(i); bool dir = f is DirectoryInfo; ulong n = Size(f);
            return new W().U32(i.Store.Id).U16(Format(i.Path, dir)).U16(0).U32(n > All ? All : (uint)n).U16(0).U32(0).U32(0).U32(0).U32(0).U32(0).U32(0).U32(i.Parent).U16(dir ? 1 : 0).U32(0).U32(0)
                .Str(f.Name).Str(Time(f.CreationTime)).Str(Time(f.LastWriteTime)).Str("").Done();
        }
        static int PropType(int p) { return p == 0xDC01 || p == 0xDC0B ? 6 : p == 0xDC02 || p == 0xDC03 ? 4 : p == 0xDC04 ? 8 : p == 0xDC41 ? 10 : 0xffff; }
        byte[] ObjectPropDesc(int p)
        {
            if (Array.IndexOf(ObjectProps, p) < 0) throw new Stop(NoObjectProp); int t = PropType(p); W w = new W().U16(p).U16(t).U8((byte)(p == 0xDC07 ? 1 : 0));
            if (t == 6) w.U32(0); else if (t == 4) w.U16(0); else if (t == 8) w.U64(0); else if (t == 10) w.U64(0).U64(0); else w.Str(""); return w.U32(0).U8(0).Done();
        }
        void ObjectProp(W w, Item i, int p) { ObjectProp(w, i, Info(i), p); }
        void ObjectProp(W w, Item i, FileSystemInfo f, int p)
        {
            switch (p)
            {
                case 0xDC01: w.U32(i.Store.Id); break;
                case 0xDC02: w.U16(Format(i.Path, f is DirectoryInfo)); break;
                case 0xDC03: w.U16(0); break;
                case 0xDC04: w.U64(Size(f)); break;
                case 0xDC07: case 0xDC44: w.Str(f.Name); break;
                case 0xDC08: w.Str(Time(f.CreationTime)); break;
                case 0xDC09: w.Str(Time(f.LastWriteTime)); break;
                case 0xDC0B: w.U32(i.Parent); break;
                case 0xDC41: using (MD5 m = MD5.Create()) w.Bytes(m.ComputeHash(Encoding.Unicode.GetBytes(i.Store.Id + "|" + i.Path.ToLowerInvariant()))); break;     // only a stable number for the place, nothing secret
                default: throw new Stop(NoObjectProp);
            }
        }
        byte[] PropList()
        {
            uint handle = par[0], format = par[1], prop = par[2], group = par[3], depth = par[4]; if (prop == 0) throw new Stop(group == 0 ? BadParameter : NoGroup); if (depth > 1) throw new Stop(NoDepth);
            if (prop != All && Array.IndexOf(ObjectProps, (int)prop) < 0) throw new Stop(NoObjectProp);
            List<Item> l = handle == 0 || handle == All ? List(All, All, format) : depth == 1 ? List(All, handle, format) : new List<Item> { Get(handle) };
            W w = new W(); uint n = 0;
            foreach (Item i in l)
            {
                FileSystemInfo f; try { f = Info(i); } catch (Stop) { continue; }                            // vanished in the meantime
                foreach (int p in ObjectProps) if (prop == All || prop == p) { w.U32(i.Id).U16(p).U16(PropType(p)); ObjectProp(w, i, f, p); n++; }
            }
            return new W().U32(n).Bytes(w.Done()).Done();
        }
    }
}
