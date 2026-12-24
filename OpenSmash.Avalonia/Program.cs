using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Styling;
using Avalonia.Themes.Fluent;
using Avalonia.Media;

namespace OpenSmash;

internal static class Program
{
    internal static string[] Arguments = [];
    [STAThread]
    public static void Main(string[] args)
    {
        if(args.Contains("--licenses")) { Core.LegalNotices.Open(); return; }
        if(args.Contains("--source-info")) { Console.WriteLine(System.Text.Json.JsonSerializer.Serialize(Core.BootstrapSource.Bundled())); return; }
        // (no window) --online-pass --project <folder>: a fresh lobby ticket in <folder>/build/cache/online_pass.txt from
        // the session signed in here, for a game started without this launcher (tools/mac/launch.sh, the web launcher)
        if(args.Contains("--online-pass"))
        {
            int at=Array.IndexOf(args,"--project");
            string root=Path.GetFullPath(at>=0&&at+1<args.Length?args[at+1]:Environment.CurrentDirectory);
            Environment.ExitCode=Core.OnlinePass.WriteForStartAsync(root,Console.WriteLine).GetAwaiter().GetResult();
            return;
        }
        // (no window) --setup [--project <folder>] [--game <folder>] [--keys <folder>] [--firmware <folder>]: the setup of a
        // finished package; folders that are not named are those of the last time
        if(args.Contains("--setup")) { Environment.ExitCode=SetUp(args); return; }
        Arguments = args;
        LauncherCrash.Install();   // (v0.5.5: the launcher's own crashes written and reported; MainWindow.SetupReports.cs)
        AppBuilder.Configure<App>().UsePlatformDetect().WithInterFont().LogToTrace()
            .StartWithClassicDesktopLifetime(args);
    }

    static int SetUp(string[] args)
    {
        string? Named(string option){int at=Array.IndexOf(args,option);return at>=0&&at+1<args.Length?args[at+1]:null;}
        try
        {
            var project=new Core.Project(Named("--project")??Core.Project.AtLauncherLocation(AppContext.BaseDirectory)??Environment.CurrentDirectory,Core.Project.CurrentPlatform);
            if(!project.IsFinished){Console.WriteLine("ERROR: this OpenSmash is one to build: use its installer");return 2;}
            var last=Core.GameFiles.GameSetup.SavedFolders(project.Root);
            Core.GameFiles.GameSetup.RunLogged(project.Root,new(Named("--game")??last.GetValueOrDefault("game",""),Named("--keys")??last.GetValueOrDefault("keys",""),Named("--firmware")),Console.WriteLine);
            return 0;
        }
        catch(Exception error) when(error is Core.GameFiles.GameFilesException or IOException or UnauthorizedAccessException or ArgumentException){Console.WriteLine("ERROR: "+error.Message);return 1;}
    }
}

public sealed class App : Application
{
    public override void Initialize()
    {
        RequestedThemeVariant = ThemeVariant.Dark;
        var theme = new FluentTheme();
        theme.Palettes[ThemeVariant.Dark] = new ColorPaletteResources { Accent = Color.Parse("#FF3B30") };
        Styles.Add(theme);
    }

    public override void OnFrameworkInitializationCompleted()
    {
        if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            desktop.MainWindow = new MainWindow(Program.Arguments);
        base.OnFrameworkInitializationCompleted();
    }
}
