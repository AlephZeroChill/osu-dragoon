using Avalonia.Threading;
using OpenSmash.Core;
using OpenSmash.Core.GameFiles;

namespace OpenSmash;

// The setup where the program came finished in a package: the player's own files are read right here, which takes a moment
// (OpenSmash.Core/GameFiles). So it runs by itself: the folders are looked at as they are chosen or found, and when the game
// is in them and was not set up yet, it is. A build from source goes through its installer instead (Install).
public sealed partial class MainWindow
{
    int _scanTurn;
    string _setUpBefore="";   // (the folders that the setup started from by itself: once, or one that fails would start again and again)

    async Task ScanFolders()
    {
        if(_project?.IsFinished!=true||Surface.IsInstalling)return;
        int turn=++_scanTurn;
        var p=_project;
        string game=Surface.GameFolder,keys=Surface.KeysFolder;
        if(!Surface.CheckFolders())return;
        Surface.ShowScan("Looking at your game files…",null);
        GameScan? scan=null;string problem="";
        try{scan=await Task.Run(()=>GameScan.Of(game,keys));problem=scan.Problem??"";}
        catch(Exception error) when(error is GameFilesException or IOException or UnauthorizedAccessException){problem=error.Message;}
        if(_closed||turn!=_scanTurn||p!=_project||Surface.IsInstalling)return;
        if(scan==null||problem!=""){Surface.ShowScan(problem,false);return;}
        bool compressed=scan.Contents.Any(c=>c.Container?.EndsWith(".nsz",StringComparison.OrdinalIgnoreCase)==true);
        int dlc=scan.Contents.Where(c=>c.App==scan.Program.App&&c.Kind=="dlc").Select(c=>c.TitleId).Distinct().Count();
        Surface.ShowScan($"Super Smash Bros. Ultimate {GameVersion.Required}"+(dlc>0?$", {dlc} DLC items":", no DLC")
            +(compressed?". It is compressed (.nsz): setup makes a plain copy first, which takes minutes and about 20 GB.":""),true);
        if(p.IsBuilt||compressed||Surface.HasPrompt||Surface.CurrentView!="installer:setup"||_setUpBefore==game+"\n"+keys)return;
        _setUpBefore=game+"\n"+keys;
        await SetUp(p);
    }

    async Task SetUp(Project p)
    {
        if(!Surface.CheckFolders()){Surface.Alert("CHOOSE YOUR FILES","The line under each folder says what is missing.");return;}
        var folders=new SetupFolders(Surface.GameFolder,Surface.KeysFolder,Surface.FirmwareFolder);
        Surface.BeginInstall();_installerCancel=new CancellationTokenSource();int exit=1;bool report=false;
        try
        {
            var stop=_installerCancel.Token;
            await Task.Run(()=>GameSetup.RunLogged(p.Root,folders,line=>Dispatcher.UIThread.Post(()=>Surface.ReceiveInstallLine(line)),stop),stop);
            exit=0;
        }
        catch(OperationCanceledException){exit=130;Surface.ReceiveInstallLine("Setup stopped.");}
        catch(Exception error){report=error is not GameFilesException;Surface.ReceiveInstallLine("ERROR: "+error.Message);}
        finally
        {
            await Dispatcher.UIThread.InvokeAsync(()=>{},DispatcherPriority.Background);   // (the lines still on their way come first)
            _installerCancel.Dispose();_installerCancel=null;
            Surface.EndInstall(exit);
            if(report&&!_closeAfterInstall)ReportInstallStop(p,exit);
            Surface.SetProject(p);
            if(_closeAfterInstall)Close();
        }
    }
}
