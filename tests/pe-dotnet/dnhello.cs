// .NET Framework 4 console test for WiniOS (docs/m4/dotnet.md). One line per step on stdout,
// "[dotnet] ok" at the end; any failure prints "[dotnet] FAIL ..." and exits with 1.
//
// Environment: DNHELLO_BENCH_MS=<n>  run the CPU loop for about n ms and print its rate
//              (default 0: skipped), to compare Mono's JIT with its interpreter under Box64.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Threading;

static class DnHello
{
    static readonly Stopwatch clock = Stopwatch.StartNew();
    static int failures;

    static void Say(string text)
    {
        Console.WriteLine("[dotnet] {0,6} ms  {1}", clock.ElapsedMilliseconds, text);
        Console.Out.Flush();
    }

    static void Check(string what, bool ok, string detail)
    {
        if (ok) { Say(what + ": " + detail); return; }
        failures++;
        Console.WriteLine("[dotnet] FAIL " + what + ": " + detail);
    }

    static string RuntimeName()
    {
        Type mono = Type.GetType("Mono.Runtime");
        if (mono == null) return "not Mono (Microsoft .NET Framework?)";
        MethodInfo name = mono.GetMethod("GetDisplayName", BindingFlags.NonPublic | BindingFlags.Static);
        return "Mono " + (name != null ? (string)name.Invoke(null, null) : "?");
    }

    sealed class TestException : Exception
    {
        public readonly int Code;
        public TestException(int code) : base("thrown on purpose") { Code = code; }
    }

    static int Thrower(int depth)
    {
        if (depth == 0) throw new TestException(42);
        return Thrower(depth - 1) + 1;
    }

    static double Bench(int ms)
    {
        // integer and floating point work with a call in the loop; returns million iterations per second
        var sw = Stopwatch.StartNew();
        long n = 0;
        uint x = 12345;
        double acc = 0;
        while (sw.ElapsedMilliseconds < ms)
        {
            for (int i = 0; i < 100000; i++)
            {
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                acc += Math.Sqrt(x & 0xffff);
            }
            n += 100000;
        }
        GC.KeepAlive(acc);
        return n / 1e6 / sw.Elapsed.TotalSeconds;
    }

    static int Main(string[] args)
    {
        Say("start: " + RuntimeName());
        Say(string.Format("CLR {0}, {1}-bit process, OS {2}, {3} processors, PROCESSOR_ARCHITECTURE={4}",
            Environment.Version, IntPtr.Size * 8, Environment.OSVersion, Environment.ProcessorCount,
            Environment.GetEnvironmentVariable("PROCESSOR_ARCHITECTURE")));
        Say("corlib: " + typeof(object).Assembly.Location);
        Say("args: " + args.Length + (args.Length > 0 ? " (" + string.Join(" ", args) + ")" : ""));

        // arithmetic
        long sum = 0;
        for (int i = 1; i <= 100000; i++) sum += (long)i * i % 7;
        decimal money = 1234.5m * 3;
        double root = Math.Sqrt(2.0);
        Check("arithmetic", sum == 299997 && money == 3703.5m && Math.Abs(root * root - 2.0) < 1e-12,
              string.Format("sum {0}, decimal {1}, sqrt2 {2:R}", sum, money, root));

        // string formatting (culture-independent and current culture)
        string s = string.Format(System.Globalization.CultureInfo.InvariantCulture,
                                 "{0:N2}|{1:X8}|{2:yyyy-MM-dd}|{3,5}|{4:P1}", 1234567.891, 48879, new DateTime(2026, 12, 21), "ab", 0.256);
        Check("format", s == "1,234,567.89|0000BEEF|2026-12-21|   ab|25.6 %" || s == "1,234,567.89|0000BEEF|2026-12-21|   ab|25.6%", s);
        var sb = new StringBuilder();
        foreach (char c in "WiniOS") sb.Insert(0, c);
        Check("stringbuilder", sb.ToString() == "SOiniW", sb.ToString());

        // List<T> sort, LINQ, Dictionary
        var rng = new Random(1);
        var list = new List<int>();
        for (int i = 0; i < 20000; i++) list.Add(rng.Next(1000000));
        list.Sort();
        bool sorted = true;
        for (int i = 1; i < list.Count; i++) if (list[i - 1] > list[i]) sorted = false;
        var words = new List<string> { "pear", "Apple", "fig", "banana", "cherry" };
        words.Sort(StringComparer.OrdinalIgnoreCase);
        var byLength = words.GroupBy(w => w.Length).ToDictionary(g => g.Key, g => g.Count());
        Check("list sort", sorted && words[0] == "Apple" && words[4] == "pear" && byLength[6] == 2,
              string.Format("{0} ints sorted, words {1}", list.Count, string.Join(",", words)));

        // exceptions: thrown through several frames, caught, finally run
        bool finallyRan = false;
        int code = 0;
        string trace = "";
        try { try { Thrower(5); } finally { finallyRan = true; } }
        catch (TestException e) { code = e.Code; trace = e.StackTrace ?? ""; }
        Check("try/catch", code == 42 && finallyRan && trace.Contains("Thrower"), "caught TestException 42, " +
              trace.Split('\n').Length + " stack lines");
        // a fault in managed code that the runtime turns into an exception (null check)
        bool nullCaught = false;
        try { string none = args.Length > 1000 ? "x" : null; code = none.Length; }
        catch (NullReferenceException) { nullCaught = true; }
        Check("null reference", nullCaught, "NullReferenceException caught");
        bool divCaught = false;
        try { int zero = args.Length > 1000 ? 1 : 0; code = 10 / zero; }
        catch (DivideByZeroException) { divCaught = true; }
        Check("divide by zero", divCaught, "DivideByZeroException caught");

        // file I/O in the temp folder
        string path = Path.Combine(Path.GetTempPath(), "dnhello-" + Process.GetCurrentProcess().Id + ".txt");
        try
        {
            File.WriteAllText(path, "line one\r\nline two \u00e4\u00f6\u00fc\r\n", Encoding.UTF8);
            File.AppendAllText(path, "line three\r\n");
            string[] lines = File.ReadAllLines(path);
            long size = new FileInfo(path).Length;
            File.Delete(path);
            Check("file I/O", lines.Length == 3 && lines[1].EndsWith("\u00e4\u00f6\u00fc") && !File.Exists(path),
                  string.Format("{0} lines, {1} bytes in {2}", lines.Length, size, Path.GetDirectoryName(path)));
        }
        catch (Exception e) { Check("file I/O", false, e.GetType().Name + ": " + e.Message + " (" + path + ")"); }

        // threads and garbage collection: the collector has to stop the other threads
        int threadsDone = 0;
        var threads = new List<Thread>();
        for (int t = 0; t < 4; t++)
        {
            var th = new Thread(() =>
            {
                var keep = new List<byte[]>();
                for (int i = 0; i < 2000; i++) { keep.Add(new byte[4096]); if (keep.Count > 50) keep.RemoveAt(0); }
                Interlocked.Increment(ref threadsDone);
            });
            th.Start();
            threads.Add(th);
        }
        int before = GC.CollectionCount(0);
        for (int i = 0; i < 5; i++) { GC.Collect(); Thread.Sleep(1); }
        foreach (var th in threads) th.Join();
        Check("threads + GC", threadsDone == 4 && GC.CollectionCount(0) > before,
              string.Format("4 threads done, {0} collections, {1} KB in use", GC.CollectionCount(0), GC.GetTotalMemory(false) / 1024));
        int pooled = 0;
        using (var done = new ManualResetEvent(false))
        {
            ThreadPool.QueueUserWorkItem(_ => { pooled = Thread.CurrentThread.IsThreadPoolThread ? 1 : -1; done.Set(); });
            Check("thread pool", done.WaitOne(20000) && pooled == 1, "work item ran");
        }

        int benchMs;
        if (int.TryParse(Environment.GetEnvironmentVariable("DNHELLO_BENCH_MS"), out benchMs) && benchMs > 0)
            Say(string.Format(System.Globalization.CultureInfo.InvariantCulture, "bench: {0:F2} M iterations/s", Bench(benchMs)));

        if (failures > 0) { Console.WriteLine("[dotnet] FAILED: " + failures + " checks"); return 1; }
        Say("total");
        Console.WriteLine("[dotnet] ok");
        return 0;
    }
}
