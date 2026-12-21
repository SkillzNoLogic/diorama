// XNA check for WiniOS (docs/m4/dotnet.md): does FNA, Wine Mono's replacement for the XNA 4.0
// assemblies, load, and how far does a Game get? Not meant to draw: the output records what FNA
// asks for (SDL3 video, a Direct3D 11 / Vulkan / OpenGL device through FNA3D, sound through FAudio).
// Lines on stdout start with "[xna]"; the last one is "[xna] done".
//
// Environment: DNXNA_RUN=1  also create a Game with a GraphicsDeviceManager and run one frame.
using System;
using System.Reflection;
using Microsoft.Xna.Framework;
using Microsoft.Xna.Framework.Graphics;

sealed class OneFrameGame : Game
{
    readonly GraphicsDeviceManager graphics;
    public OneFrameGame() { graphics = new GraphicsDeviceManager(this); }
    protected override void Draw(GameTime gameTime)
    {
        GraphicsDevice.Clear(Color.CornflowerBlue);
        Console.WriteLine("[xna] frame drawn: adapter \"{0}\", back buffer {1}x{2}",
            GraphicsDevice.Adapter.Description, GraphicsDevice.PresentationParameters.BackBufferWidth,
            GraphicsDevice.PresentationParameters.BackBufferHeight);
        Exit();
    }
}

static class DnXna
{
    static void Step(string what, Action body)
    {
        try { body(); }
        catch (Exception e)
        {
            Exception inner = e;
            while (inner.InnerException != null) inner = inner.InnerException;
            Console.WriteLine("[xna] {0}: FAILED with {1}: {2}", what, inner.GetType().FullName, inner.Message);
        }
        Console.Out.Flush();
    }

    static int Main()
    {
        Console.WriteLine("[xna] start");
        Step("assembly", () =>
        {
            Assembly a = typeof(Game).Assembly;
            Console.WriteLine("[xna] Game comes from {0}", a.FullName);
            Console.WriteLine("[xna]   file {0}", a.Location);
            foreach (AssemblyName r in a.GetReferencedAssemblies()) Console.WriteLine("[xna]   references {0}", r.Name);
        });
        Step("math", () =>
        {
            Vector3 v = Vector3.Transform(new Vector3(1, 0, 0), Matrix.CreateRotationZ(MathHelper.PiOver2));
            Console.WriteLine("[xna] math (managed only): rotated vector {0:F1},{1:F1},{2:F1}", v.X, v.Y, v.Z);
        });
        if (Environment.GetEnvironmentVariable("DNXNA_RUN") == "1")
            Step("game", () => { using (var game = new OneFrameGame()) game.Run(); Console.WriteLine("[xna] game ran and exited"); });
        Console.WriteLine("[xna] done");
        return 0;
    }
}
