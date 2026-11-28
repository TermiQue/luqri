using System.Runtime.CompilerServices;
using Forms = System.Windows.Forms;

namespace Luqri;

internal static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        if (args is ["--window-session"])
        {
            RunFrontend();
            return;
        }

        const string name = @"Local\Luqri.Windows";
        using var instance = new Mutex(false, name, out var first);
        using var requestSettings = new EventWaitHandle(false, EventResetMode.AutoReset, name + ".Settings");
        if (!first)
        {
            if (!args.Contains(StartupRegistration.Argument)) requestSettings.Set();
            return;
        }

        Forms.Application.EnableVisualStyles();
        Forms.Application.SetCompatibleTextRenderingDefault(false);
        using var core = new ResidentApp(requestSettings, args.Contains("--settings"));
        Forms.Application.Run(core);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void RunFrontend()
    {
        var app = new App(new WindowSession(Console.OpenStandardInput(), Console.OpenStandardOutput()));
        app.InitializeComponent();
        app.Run();
    }
}
