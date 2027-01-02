// "Files over USB": shows the files of this Windows to a PC at the other end of the USB cable, like "File transfer" on Android. Starts with every sign-in (setup\file_transfer.ps1), waits
// without using the processor, and asks on the screen every time a cable goes in. Without a "Yes" the PC sees an empty phone. It has the rights of the signed-in user, not more.
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

[assembly: System.Reflection.AssemblyTitle("Files over USB")]
[assembly: System.Reflection.AssemblyVersion("1.0.0.0")]

namespace F6Files
{
    sealed class Question : Form
    {
        readonly Action<bool> answer;
        public Question(string title, string text, string yes, string no, Action<bool> a)
        {
            answer = a; Text = "Files over USB"; FormBorderStyle = FormBorderStyle.None; TopMost = true; ShowInTaskbar = false; StartPosition = FormStartPosition.Manual; BackColor = Color.FromArgb(32, 34, 40); ForeColor = Color.White;
            Font = new Font("Segoe UI", 11); AutoSize = true; AutoSizeMode = AutoSizeMode.GrowAndShrink; Padding = new Padding(1);
            int u = Font.Height; TableLayoutPanel t = new TableLayoutPanel { AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, ColumnCount = 2, Padding = new Padding(u), Dock = DockStyle.Fill };
            int width = Math.Min(20 * u, Screen.PrimaryScreen.WorkingArea.Width - 4 * u);
            Label h = new Label { Text = title, Font = new Font("Segoe UI Semibold", 14), AutoSize = true, MaximumSize = new Size(width, 0), Margin = new Padding(0, 0, 0, u / 2) }; t.Controls.Add(h, 0, 0); t.SetColumnSpan(h, 2);
            Label l = new Label { Text = text, ForeColor = Color.FromArgb(200, 204, 212), AutoSize = true, MaximumSize = new Size(width, 0), Margin = new Padding(0, 0, 0, u) }; t.Controls.Add(l, 0, 1); t.SetColumnSpan(l, 2);
            t.Controls.Add(Make(yes, Color.FromArgb(47, 111, 237), true, u), 0, 2); t.Controls.Add(Make(no, Color.FromArgb(58, 62, 72), false, u), 1, 2); Controls.Add(t);
        }
        Button Make(string text, Color c, bool yes, int u)
        {
            Button b = new Button { Text = text, BackColor = c, FlatStyle = FlatStyle.Flat, AutoSize = true, Padding = new Padding(u / 2, u / 4, u / 2, u / 4), Margin = new Padding(0, 0, u / 2, 0) }; b.FlatAppearance.BorderSize = 0; b.Click += (o, e) => { Hide(); answer(yes); }; return b;
        }
        protected override bool ShowWithoutActivation { get { return true; } }          // never takes the keyboard away from what is being typed
        public void Pop() { Rectangle r = Screen.PrimaryScreen.WorkingArea; Show(); Location = new Point(r.Left + (r.Width - Width) / 2, r.Bottom - Height - Font.Height); }
    }

    sealed class App : ApplicationContext
    {
        readonly NotifyIcon tray; readonly ToolStripMenuItem share; readonly Question question, update; readonly System.Windows.Forms.Timer report = new System.Windows.Forms.Timer { Interval = 4000 }; string package; readonly Server server; readonly AutoResetEvent change = new AutoResetEvent(false); readonly Watcher watcher; volatile UsbLink link; volatile bool asleep; bool connected;
        static readonly object LogGate = new object(); static string logFile;

        sealed class Relay : ILink                                                       // the server lives longer than one connection
        {
            public volatile UsbLink To; UsbLink L { get { UsbLink l = To; if (l == null) throw new LinkDown("no connection"); return l; } }
            public int MaxPacket { get { return 512; } }
            public int Read(byte[] b, int n) { return L.Read(b, n); }
            public void ReadEnd() { L.ReadEnd(); }
            public void Write(byte[] b, int n, bool last) { L.Write(b, n, last); }
            public void SendEvent(byte[] d) { UsbLink l = To; if (l != null) l.SendEvent(d); }
        }
        readonly Relay relay = new Relay();

        // Windows tells every window with this registration when the USB device appears, and when the screen goes off and on: no asking again and again
        sealed class Watcher : NativeWindow
        {
            [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr RegisterDeviceNotification(IntPtr h, byte[] filter, uint flags);
            [DllImport("user32.dll", SetLastError = true)] static extern IntPtr RegisterPowerSettingNotification(IntPtr h, ref Guid g, uint flags);
            [DllImport("user32.dll", SetLastError = true)] static extern IntPtr RegisterSuspendResumeNotification(IntPtr h, uint flags);
            readonly Action changed; readonly Action<string, int> power;
            static readonly Guid Display = new Guid("6fe69556-704a-47a0-8f24-c28d936fda47");
            public Watcher(Action a, Action<string, int> b)
            {
                changed = a; power = b; CreateHandle(new CreateParams()); byte[] f = new byte[32]; BitConverter.GetBytes(32).CopyTo(f, 0); BitConverter.GetBytes(5).CopyTo(f, 4); UsbLink.Interface.ToByteArray().CopyTo(f, 12); RegisterDeviceNotification(Handle, f, 0);
                Guid g = Display; RegisterPowerSettingNotification(Handle, ref g, 0); RegisterSuspendResumeNotification(Handle, 0);
            }
            protected override void WndProc(ref Message m) { if (m.Msg == 0x219) changed(); else if (m.Msg == 0x218) Power((int)m.WParam.ToInt64(), m.LParam); base.WndProc(ref m); }
            void Power(int what, IntPtr data)
            {
                if (what != 0x8013) { power("power", what); return; }
                power("screen", Marshal.ReadInt32(data, 20));             // the only setting asked for: 0 off, 1 on, 2 dimmed
            }
        }

        public App()
        {
            question = new Question("Show your files to the PC?", "The PC on the USB cable can then see, copy, change and delete the files on this phone, until you pull the cable.", "Show files", "Not now", yes => { if (yes && connected) server.Allowed = true; Update(); }); IntPtr h = question.Handle;
            // the installer window on the PC puts an update into Downloads\F6_update_..., UPDATE.cmd as the last file. Windows still asks for permission before anything is installed
            update = new Question("Install the update?", "The PC has sent newer drivers and settings for this phone. Your programs and files stay. Windows asks for your permission next, and the phone restarts once.", "Install now", "Later", yes => { if (yes) try { System.Diagnostics.Process.Start(package); } catch (Win32Exception) { } }); h = update.Handle;
            report.Tick += (o, e) => PhoneInfo.Write();
            share = new ToolStripMenuItem("Show files to the PC") { Enabled = false }; share.Click += (o, e) => { question.Hide(); server.Allowed = !server.Allowed; Update(); };
            ContextMenuStrip menu = new ContextMenuStrip(); menu.Items.Add(share); tray = new NotifyIcon { Icon = Draw(), ContextMenuStrip = menu, Text = "Files over USB: no PC", Visible = false };
            server = new Server(relay, Stores()) { DeviceName = "Poco F6", Log = Log, Battery = () => (int)Math.Round(100 * SystemInformation.PowerStatus.BatteryLifePercent) };
            if (File.Exists(Path.Combine(Path.GetDirectoryName(logFile), "trace"))) server.Trace = Log;       // an empty file with this name switches it on
            server.Received = p => { if (System.Text.RegularExpressions.Regex.IsMatch(p, @"\\F6_update[^\\]*\\UPDATE\.cmd$", System.Text.RegularExpressions.RegexOptions.IgnoreCase)) Later(() => { package = p; update.Pop(); }); };
            server.SessionOpened = () => Later(() => { connected = true; Update(); if (!server.Allowed) question.Pop(); });
            watcher = new Watcher(() => change.Set(), Power); new Thread(Work) { IsBackground = true, Name = "work" }.Start();
        }
        void Later(Action a) { try { question.BeginInvoke(a); } catch (InvalidOperationException) { } }
        // While the files are shown the phone does not fall asleep by itself: asleep it answers so slowly that the PC's Explorer hangs. The button and "Not now" work as always
        [DllImport("kernel32.dll")] static extern uint SetThreadExecutionState(uint f);
        void Update() { if (server.Allowed) PhoneInfo.Write(); report.Enabled = server.Allowed; SetThreadExecutionState(connected && server.Allowed ? 0x80000001u : 0x80000000u); tray.Visible = connected; share.Enabled = connected; share.Checked = server.Allowed; tray.Text = server.Allowed ? "Files over USB: the PC sees your files" : "Files over USB: the PC sees nothing"; }

        // The phone goes to sleep (4, not when only the screen goes off; all programs stand still right after this message): pull the cable while there is still time. The PC then sees a pulled cable
        // instead of a phone that never answers. Back when the screen is on again, not at the short moments in which Windows looks after itself during the sleep (18, and 7 as well)
        void Power(string what, int value)
        {
            if (server.Trace != null) Log(what + " = " + value); bool off = what == "power" && value == 4, on = what == "screen" && value != 0; if (off == on || off == asleep) return; asleep = off;
            if (!off) { Cable.Back(); Log("awake"); change.Set(); return; }
            UsbLink l = link; string s = Cable.Pull(); if (l != null) l.Leave(); for (int i = 0; i < 20 && link != null; i++) Thread.Sleep(50);     // let go of the USB device before everything stands still
            Log("the phone falls asleep: " + s + (link == null ? "" : ", USB device still open"));
        }
        void Work()
        {
            while (true)
            {
                try
                {
                    link = asleep ? null : UsbLink.Open(Log); if (link == null) { change.WaitOne(asleep || UsbLink.Find(UsbLink.Interface) == null ? 60000 : 2000); Thread.Sleep(500); continue; }
                    link.Busy = () => server.Busy; link.Lost = Lost; link.Trace = server.Trace; relay.To = link; if (asleep) link.Leave(); server.Fresh(); int errors = 0; DateTime last = DateTime.MinValue;
                    while (!link.Dead)
                    {
                        try { server.Run(); }
                        catch (Cancelled) { }
                        catch (LinkDown e) { if (DateTime.UtcNow - last > TimeSpan.FromSeconds(30)) errors = 0; last = DateTime.UtcNow; if (++errors <= 3) Log("transfer: " + e.Message); server.Reset(); if (errors > 40) break; Thread.Sleep(500); }
                    }
                }
                catch (Exception e) { Log(e.GetType().Name + ": " + e.Message); Thread.Sleep(2000); }
                relay.To = null; if (link != null) link.Dispose(); link = null; Lost();
            }
        }
        // the next cable may lead to another PC: ask again
        void Lost() { server.Allowed = false; Later(() => { connected = false; question.Hide(); Update(); }); }

        [DllImport("shell32.dll")] static extern int SHGetKnownFolderPath([MarshalAs(UnmanagedType.LPStruct)] Guid id, uint f, IntPtr t, out IntPtr p);
        static List<Store> Stores()
        {
            string drive = Path.GetPathRoot(Environment.GetFolderPath(Environment.SpecialFolder.Windows)); Store my = new Store { Id = 0x10001, Name = "My files", Drive = drive };
            foreach (Environment.SpecialFolder f in new[] { Environment.SpecialFolder.DesktopDirectory, Environment.SpecialFolder.MyDocuments, Environment.SpecialFolder.MyMusic, Environment.SpecialFolder.MyPictures, Environment.SpecialFolder.MyVideos }) { string p = Environment.GetFolderPath(f); if (p != "") my.Roots.Add(p); }
            IntPtr q; if (SHGetKnownFolderPath(new Guid("374DE290-123F-4565-9164-39C4925E467B"), 0, IntPtr.Zero, out q) == 0) { my.Roots.Insert(Math.Min(2, my.Roots.Count), Marshal.PtrToStringUni(q)); Marshal.FreeCoTaskMem(q); }
            return new List<Store> { my, new Store { Id = 0x20001, Name = "Drive " + drive.Substring(0, 1), Drive = drive, Folder = drive } };
        }
        static Icon Draw()
        {
            int n = SystemInformation.SmallIconSize.Width; using (Bitmap b = new Bitmap(n, n)) using (Graphics g = Graphics.FromImage(b)) { float w = Math.Max(1f, n / 12f); g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias; using (Pen p = new Pen(Color.White, w)) { g.DrawRectangle(p, n * 0.28f, w, n * 0.44f, n - 2 * w - 1); g.DrawLine(p, n * 0.43f, n * 0.8f, n * 0.57f, n * 0.8f); } return Icon.FromHandle(b.GetHicon()); }
        }
        // no file names in it, only what the connection did
        static void Log(string s)
        {
            lock (LogGate) try { if (File.Exists(logFile) && new FileInfo(logFile).Length > 256 * 1024) File.Delete(logFile); File.AppendAllText(logFile, DateTime.Now.ToString("MM-dd HH:mm:ss.fff ") + s + Environment.NewLine); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }

        [DllImport("user32.dll")] static extern bool SetProcessDPIAware();
        [STAThread] static void Main()
        {
            Server.LongPaths(); bool first; using (Mutex m = new Mutex(true, @"Local\F6Files", out first))
            {
                if (!first) return; string d = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "F6Files"); Directory.CreateDirectory(d); logFile = Path.Combine(d, "log.txt"); Log("---- started");
                SetProcessDPIAware(); Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false); Application.Run(new App());
            }
        }
    }
}
