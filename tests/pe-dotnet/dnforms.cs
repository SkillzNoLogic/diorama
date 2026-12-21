// Windows Forms test for WiniOS (docs/m4/dotnet.md): a window with a label and a button.
// Lines on stdout: "[winforms] start", "[winforms] shown" once the window is on screen,
// "[winforms] click N" for every button press (a tap, or the one the program makes itself),
// "[winforms] closed" at the end.
//
// Environment: DNFORMS_CLOSE_MS=<n>  close the window n ms after it is shown (default: stays
//              open until it is closed by hand); half-way there the program presses its own button.
using System;
using System.Drawing;
using System.Windows.Forms;

sealed class TestForm : Form
{
    readonly Label label = new Label();
    readonly Button button = new Button();
    readonly Timer timer = new Timer();
    int clicks, ticks;
    readonly int closeMs;

    static void Say(string text) { Console.WriteLine("[winforms] " + text); Console.Out.Flush(); }

    public TestForm(int closeMs)
    {
        this.closeMs = closeMs;
        Text = "WiniOS .NET test";
        ClientSize = new Size(360, 160);
        StartPosition = FormStartPosition.CenterScreen;

        label.Text = "Windows Forms on " + (Type.GetType("Mono.Runtime") != null ? "Wine Mono" : ".NET Framework")
                     + " " + Environment.Version;
        label.Location = new Point(16, 16);
        label.Size = new Size(328, 48);

        button.Text = "Press me";
        button.Location = new Point(16, 80);
        button.Size = new Size(140, 48);
        button.Click += (s, e) => { clicks++; button.Text = "Pressed " + clicks; Say("click " + clicks); };

        Controls.Add(label);
        Controls.Add(button);

        Shown += (s, e) =>
        {
            Say(string.Format("shown {0}x{1} at {2},{3}, font {4} {5} pt, DPI {6}", Width, Height, Left, Top,
                              Font.Name, Font.SizeInPoints, CreateGraphics().DpiX));
            if (closeMs > 0) { timer.Interval = Math.Max(closeMs / 2, 1); timer.Start(); }
        };
        timer.Tick += (s, e) =>
        {
            if (++ticks == 1) button.PerformClick();
            else { timer.Stop(); Close(); }
        };
        FormClosed += (s, e) => Say("closed after " + clicks + " clicks");
    }

    [STAThread]
    static int Main()
    {
        Say("start");
        int ms;
        int.TryParse(Environment.GetEnvironmentVariable("DNFORMS_CLOSE_MS"), out ms);
        try
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new TestForm(ms));
        }
        catch (Exception e)
        {
            Console.WriteLine("[winforms] FAIL " + e);
            return 1;
        }
        Say("ok");
        return 0;
    }
}
