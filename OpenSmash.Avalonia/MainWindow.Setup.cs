using Avalonia.Threading;
using OpenSmash.Core;
using OpenSmash.Core.GameImport;
using OpenSmash.Launcher;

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
        if(!Surface.CheckFolders()&&!Surface.FilesWrong)return;   // (looked at again: they may be right now)
        Surface.CheckingFiles=true;
        GameScan? scan=null;string problem="";
        try{scan=await Task.Run(()=>GameScan.Of(game,keys));}
        catch(Exception error) when(error is GameFilesException or IOException or UnauthorizedAccessException){problem=error.Message;}
        if(turn!=_scanTurn)return;   // (a later look says what is there)
        Surface.CheckingFiles=false;
        if(_closed||p!=_project||Surface.IsInstalling||Surface.GameFolder!=game||Surface.KeysFolder!=keys)return;
        Surface.KnowScan(scan,problem);
        bool compressed=scan?.Contents.Any(c=>c.Container?.EndsWith(".nsz",StringComparison.OrdinalIgnoreCase)==true)==true;
        if(scan?.Program==null||p.IsBuilt||compressed||Surface.HasPrompt||Surface.CurrentView!="installer:setup"||_setUpBefore==game+"\n"+keys)return;
        _setUpBefore=game+"\n"+keys;
        await SetUp(p);
    }

    async Task SetUp(Project p)
    {
        if(!Surface.CheckFolders()||Surface.FilesWrong){Surface.SayFilesWrong();return;}
        Directory.CreateDirectory(p.PathIn("build","logs"));
        using var alone=OneSetup.Begin(p);
        if(alone==null){Surface.Alert("Setup is running already","Another launcher is setting up this folder. Close it first.");return;}
        var folders=new SetupFolders(Surface.GameFolder,Surface.KeysFolder,Surface.FirmwareFolder);
        ChosenFolders.Keep(p,folders.Game,folders.Keys,folders.Firmware,Surface.Username);
        FirstVolume.Write(p);
        Surface.BeginInstall();_installerCancel=new CancellationTokenSource();int exit=1;string last="";var awake=new KeepAwake();
        try
        {
            var stop=_installerCancel.Token;
            await Task.Run(()=>GameSetup.RunLogged(p.Root,folders,line=>Dispatcher.UIThread.Post(()=>Surface.ReceiveInstallLine(line)),stop),stop);
            exit=0;
        }
        catch(OperationCanceledException){exit=130;last="Setup stopped.";}
        catch(Exception error){last="ERROR: "+error.Message;}
        finally
        {
            await Dispatcher.UIThread.InvokeAsync(()=>{},DispatcherPriority.Background);   // (the lines still on their way come first)
            if(last!="")Surface.ReceiveInstallLine(last);
            awake.Dispose();_installerCancel.Dispose();_installerCancel=null;
            Surface.EndInstall(exit);Surface.SetProject(p);
            if(_closeAfterInstall)Close();
        }
        if(_closed||_closeAfterInstall)return;
        if(exit==0){_=GameSoundsStart();Surface.SayUnconfirmed();OfferSignIn();}
    }

    /// <summary>The game is read from the player's own file: when that is no longer where it was, Play and the shaders say so, and
    /// lead back to the setup.</summary>
    bool GameFilesMoved(Project p)
    {
        if(p.MovedGameFile is not { } file)return false;
        Surface.Confirm("Your game files have moved",UiLocale.Format("{0} is no longer in {1}. Connect its drive or run setup again.",Path.GetFileName(file),Path.GetDirectoryName(file)??""),
            ()=>Surface.Navigate("setup"),"Open setup",main:true);
        return true;
    }
}
