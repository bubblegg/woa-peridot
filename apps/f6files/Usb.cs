// The USB side of the file transfer: Windows' own driver for devices of this kind (genericusbfn.sys, USBFN\MTP) and its control codes (GenericUsbFnIoctl.h, usbfnbase.h of the SDK).
// The description of the device that the PC sees is in the registry (Control\USBFN, written by setup\file_transfer.ps1). Every signed-in user may open it, no administrator rights needed.
using System;
using System.Collections.Concurrent;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

namespace F6Files
{
    public sealed class UsbLink : ILink, IDisposable
    {
        const uint In = 0x22C00D, InEnd = 0x22C011, Out = 0x22C016, StatusIn = 0x22C018, StatusOut = 0x22C01C, ClassInfo = 0x22C022, Activate = 0x22C02C, NextEvent = 0x22C036, PipeState = 0x22C029;
        public static readonly Guid Interface = new Guid("7f1d9a52-3c0e-4d6b-9e27-f6f11e500001");

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
        [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint code, IntPtr ib, int il, IntPtr ob, int ol, IntPtr ret, IntPtr ov);
        [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetOverlappedResult(SafeFileHandle h, IntPtr ov, out int n, bool wait);
        [DllImport("kernel32.dll", SetLastError = true)] static extern bool CancelIoEx(SafeFileHandle h, IntPtr ov);
        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_Interface_List_Size(out int len, ref Guid g, string id, uint flags);
        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_Interface_List(ref Guid g, string id, char[] buf, int len, uint flags);

        // one request at a time per Lane; it can be called off from another thread
        sealed class Lane
        {
            readonly SafeFileHandle h; readonly ManualResetEvent done = new ManualResetEvent(false), stop = new ManualResetEvent(false); readonly IntPtr ov = Marshal.AllocHGlobal(32); readonly object gate = new object(); readonly object questions; bool running, off; volatile bool stuck;
            public Lane(SafeFileHandle handle, object q) { h = handle; questions = q; }
            public int Error;
            public int Do(uint code, byte[] ib, byte[] ob, int ol, int ms)          // bytes, or -1 and Error
            {
                GCHandle a = GCHandle.Alloc(ib, GCHandleType.Pinned), b = GCHandle.Alloc(ob, GCHandleType.Pinned);
                try
                {
                    lock (gate)
                    {
                        if (off || stuck) { Error = 995; return -1; }
                        for (int i = 0; i < 32; i += 8) Marshal.WriteInt64(ov, i, 0); done.Reset(); stop.Reset(); Marshal.WriteIntPtr(ov, 24, done.SafeWaitHandle.DangerousGetHandle());
                        if (!DeviceIoControl(h, code, ib == null ? IntPtr.Zero : a.AddrOfPinnedObject(), ib == null ? 0 : ib.Length, ob == null ? IntPtr.Zero : b.AddrOfPinnedObject(), ol, IntPtr.Zero, ov)) { Error = Marshal.GetLastWin32Error(); if (Error != 997) return -1; }
                        running = true;
                    }
                    // Never in the middle of a question of the PC on the control pipe: the USB controller (Synopsys) cannot end a transfer while another question waits behind an unfinished one,
                    // and then nothing moves any more until the phone restarts (that happened when the phone had fallen asleep during a copy).
                    // A request that is called off should come back at once. If the driver keeps it, it is given up: waiting for it here would keep the device open for ever, and then
                    // the USB driver cannot start again and Windows cannot even shut down (seen after a transfer that the sleep of the phone had interrupted)
                    if (WaitHandle.WaitAny(new WaitHandle[] { done, stop }, ms) != 0) { lock (questions) CancelIoEx(h, ov); if (!done.WaitOne(3000)) { stuck = true; Error = 121; return -1; } }
                    int n; bool ok = GetOverlappedResult(h, ov, out n, false); Error = ok ? 0 : Marshal.GetLastWin32Error(); lock (gate) running = false; return ok ? n : -1;
                }
                finally { if (!stuck) { a.Free(); b.Free(); } }          // the driver may still write into the memory of a request it has kept
            }
            public void Stop(bool forGood) { lock (gate) { if (forGood) off = true; if (running) stop.Set(); } }
            public void Free() { if (!stuck) { done.Dispose(); stop.Dispose(); Marshal.FreeHGlobal(ov); } }
            public bool Stuck { get { return stuck; } }
        }

        readonly SafeFileHandle handle; readonly object questions = new object(); readonly Lane bulk, news, control, events; Thread newsThread, eventThread; readonly BlockingCollection<byte[]> queue = new BlockingCollection<byte[]>(200);
        byte[] pipeIn, pipeOut, pipeEvent; volatile bool cancelled, dead; readonly Action<string> log;
        public bool Dead { get { return dead; } }
        public Func<bool> Busy = () => false;
        public Action<string> Trace;
        public Action Lost = () => { };                                              // cable out, or the PC starts over
        public int MaxPacket { get { return 512; } }                                 // the phone's port is USB 2

        /// <summary>Null when there is no cable to a PC (Windows shows this device only then).</summary>
        public static UsbLink Open(Action<string> log)
        {
            string path = Find(Interface); if (path == null) return null;
            SafeFileHandle h = CreateFile(path, 0xC0000000, 3, IntPtr.Zero, 3, 0x40000000, IntPtr.Zero); if (h.IsInvalid) { log("open: error " + Marshal.GetLastWin32Error()); h.Dispose(); return null; }
            UsbLink l = new UsbLink(h, log); if (l.Start()) return l; l.Dispose(); return null;
        }
        internal static string Find(Guid g)
        {
            int len; if (CM_Get_Device_Interface_List_Size(out len, ref g, null, 0) != 0 || len < 2) return null;
            char[] b = new char[len]; if (CM_Get_Device_Interface_List(ref g, null, b, len, 0) != 0) return null; string path = new string(b); path = path.Substring(0, path.IndexOf('\0')); return path == "" ? null : path;
        }
        UsbLink(SafeFileHandle h, Action<string> l) { handle = h; log = l; bulk = new Lane(h, questions); news = new Lane(h, questions); control = new Lane(h, questions); events = new Lane(h, questions); }

        bool Start()
        {
            newsThread = new Thread(News) { IsBackground = true, Name = "news" }; newsThread.Start();
            if (control.Do(Activate, null, null, 0, 10000) < 0) { log("activate: error " + control.Error); return false; }
            byte[] c = new byte[0x2EC];
            for (int t = 0; !dead; t++)
            {
                // USBFN_CLASS_INFORMATION_PACKET: the description for high speed starts at 196, 12 bytes for each pipe: endpoint descriptor (7), number of the pipe at 8
                Array.Clear(c, 0, c.Length); if (control.Do(ClassInfo, null, c, c.Length, 5000) >= 0)
                    for (int i = 200; i < 200 + 12 * 16; i += 12) if (c[i] == 7 && c[i + 1] == 5) { byte[] p = BitConverter.GetBytes(BitConverter.ToUInt32(c, i + 8)); if (c[i + 3] == 3) pipeEvent = p; else if ((c[i + 2] & 0x80) != 0) pipeIn = p; else pipeOut = p; }
                if (pipeIn != null && pipeOut != null && pipeEvent != null) break; if (t == 0) log("no pipes yet, error " + control.Error);
                // This device is being replaced by a new one (the cable was pulled and put back a moment ago): let go of it, or the new one never comes
                if (control.Stuck || Gone(control.Error)) return false; Thread.Sleep(1000);
            }
            if (dead) return false; log("ready, pipes " + pipeIn[0] + " " + pipeOut[0] + " " + pipeEvent[0]); eventThread = new Thread(Events) { IsBackground = true, Name = "events" }; eventThread.Start(); return true;
        }

        static bool Gone(int error) { return error == 2 || error == 22 || error == 433 || error == 1167; }      // the device is not there any more
        int Bulk(uint code, byte[] pipe, byte[] b, int n, int ms)
        {
            if (cancelled) { cancelled = false; throw new Cancelled(); }
            int r = bulk.Do(code, pipe, b, n, ms); if (Trace != null) Trace((code == Out ? "  in " : "  out ") + n + ": " + (r < 0 ? "error " + bulk.Error + (bulk.Stuck ? " stuck" : "") : r.ToString())); if (r >= 0) return r; if (cancelled) { cancelled = false; throw new Cancelled(); } if (Gone(bulk.Error) || bulk.Stuck) dead = true; throw new LinkDown("error " + bulk.Error);
        }
        public int Read(byte[] b, int n) { return Bulk(Out, pipeOut, b, n, -1); }
        public void ReadEnd() { if (bulk.Do(Out, pipeOut, new byte[512], 512, 500) < 0 && bulk.Stuck) dead = true; }          // some systems send none: do not wait long
        public void Write(byte[] b, int n, bool last) { Bulk(last ? InEnd : In, pipeIn, b, n, 60000); }
        public void SendEvent(byte[] d) { try { queue.TryAdd(d); } catch (InvalidOperationException) { } }
        void Events() { foreach (byte[] d in queue.GetConsumingEnumerable()) { if (dead) return; int r = events.Do(In, pipeEvent, d, d.Length, 3000); if (Trace != null) Trace("event " + BitConverter.ToUInt16(d, 6).ToString("X4") + " " + BitConverter.ToUInt32(d, 12).ToString("X") + ": " + (r < 0 ? "error " + events.Error + (events.Stuck ? " stuck" : "") : r + " bytes")); } }

        // what happens on the bus, and the PC's questions beside the data: cancel, start over, status
        void News()
        {
            byte[] b = new byte[12]; int errors = 0;
            while (!dead)
            {
                if (news.Do(NextEvent, null, b, b.Length, -1) < 0)
                {
                    if (dead) return; if (++errors < 5 && !Gone(news.Error)) { Thread.Sleep(200); continue; }
                    log("bus is gone, error " + news.Error); End(); return;
                }
                errors = 0; int e = BitConverter.ToInt32(b, 0);
                if (e == 2 || e == 3 || e == 8) { log(e == 3 ? "cable out" : "the PC starts over"); Lost(); }
                else if (e == 6)
                {
                    int request = b[5], length = BitConverter.ToUInt16(b, 10); byte[] zero = new byte[4], none = new byte[0]; bool ok = true, stop = false;
                    if (Trace != null) Trace("news " + BitConverter.ToString(b, 4));
                    lock (questions)
                    {
                        if (request == 0x67) { int code = cancelled || Busy() ? 0x2019 : 0x2001; byte[] d = { 4, 0, (byte)code, (byte)(code >> 8) }; ok = Ask("status", In, zero, d, Math.Min(4, length)) && Ask("end", StatusOut, null, null, 0); }
                        else if (request == 0x64) { log("cancelled by the PC"); cancelled = stop = true; ok = length > 0 ? Ask("cancel data", Out, zero, new byte[Math.Max(64, length)], length) && Ask("end", StatusIn, null, null, 0) : Ask("end", StatusOut, null, null, 0); }
                        else if (request == 0x66) { ok = Ask("end", StatusOut, null, null, 0); log("reset by the PC"); cancelled = stop = true; }
                        else { log("other request " + request.ToString("X2")); ok = false; }
                        // Every question needs an end. The PC may have given up long ago when the phone was asleep: then its data never comes, and only a refusal makes the pipe free for the next question
                        if (!ok) Ask("refused", PipeState, zero, new byte[] { 1 }, 1);
                    }
                    if (stop) bulk.Stop(false); if (request == 0x66) Lost();          // the transfer is called off after that, see Lane.Do
                }
            }
        }
        bool Ask(string what, uint code, byte[] pipe, byte[] b, int n) { int r = control.Do(code, pipe, b, n, 2000); if (Trace != null || r < 0) log(what + ": " + (r < 0 ? "error " + control.Error : r + " bytes")); if (control.Stuck) End(); return r >= 0; }
        void End() { dead = true; bulk.Stop(true); control.Stop(true); events.Stop(true); news.Stop(true); try { queue.CompleteAdding(); } catch (ObjectDisposedException) { } Lost(); }
        /// <summary>The connection is over: every request ends, Dispose may follow.</summary>
        public void Leave() { End(); }
        public void Dispose()
        {
            End(); if (Thread.CurrentThread != newsThread && newsThread != null) newsThread.Join(5000); if (eventThread != null) eventThread.Join(5000); handle.Dispose(); foreach (Lane l in new[] { bulk, news, control, events }) l.Free(); 
        }
    }

    /// <summary>Pulls the USB cable without touching it: as long as this program holds the interface "OffBus" of our port driver (f6pmgl) open, the driver tells Windows that the PC is gone.
    /// Windows then puts its USB drivers away in the normal order, and all that follows (standby, hibernation) works as without a cable. No administrator rights needed.
    /// Not "connect again" (0x2AC11C) to the controller, as first tried: in hibernation Windows' driver then waits for a disconnection that is already over, until Windows crashes (0x9F, 1 Jan 2027).</summary>
    public static class Cable
    {
        static readonly Guid OffBus = new Guid("7f1d9a52-3c0e-4d6b-9e27-f6f11e500002"); static SafeFileHandle hold;
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);

        /// <summary>Asleep nothing on the phone answers the PC, and a question of the PC without an answer can lock the USB controller up until the phone restarts (seen on 30 Dec 2026).</summary>
        public static string Pull()
        {
            Back(); string path = UsbLink.Find(OffBus); if (path == null) return "no port driver";
            SafeFileHandle h = CreateFile(path, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); if (h.IsInvalid) return "error " + Marshal.GetLastWin32Error();
            hold = h; return "ok";
        }

        /// <summary>The cable is back in.</summary>
        public static void Back() { SafeFileHandle h = hold; hold = null; if (h != null) h.Dispose(); }
    }
}
