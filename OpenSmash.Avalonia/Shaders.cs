using System.Text.RegularExpressions;
using Avalonia.Threading;
using OpenSmash.Core;
namespace OpenSmash;
public sealed partial class MainWindow
{
    CancellationTokenSource? _shaderCancel;
    TaskCompletionSource? _shaderDone;
    async Task StopShadersForUpdate()
    {
        var done=_shaderDone;
        if(_shaderCancel is {IsCancellationRequested:false} cts)cts.Cancel();
        if(done!=null)
        {
            try{await Task.WhenAny(done.Task,Task.Delay(5000));}
            catch(Exception){}
        }
    }
    // Linux: the shaders are compiled, but the warm pass after it (tools/shader_aot.py warm_state: DXVK's and the driver's
    // code, which a match's first draws otherwise wait for) was cut short: this launcher closed, or the PC turned off.
    // An install from before warm.state has only warm.done, written when a pass had ended.
    bool WarmPending()
    {
        if(!OperatingSystem.IsLinux())return false;
        var p=RequireProject();string state=p.PathIn("dump","shadercache","warm.state");
        try{return Core.ShaderWarm.Pending(File.Exists(state)?File.ReadAllText(state):null,File.Exists(p.PathIn("dump","shadercache","warm.done")));}
        catch(IOException){return false;}
    }
    bool ShadersDone()=>ShadersCompiled()&&!WarmPending();
    bool HdrShadersPending()
    {
        if(OperatingSystem.IsMacOS())return false;
        var p=RequireProject();
        if(HdrInstall.ShaderStamp(p) is not { } stamp)return false;
        string marker=p.PathIn("dump","shadercache","complete.txt");
        if(!File.Exists(marker))return true;
        try{return !Regex.IsMatch(File.ReadAllText(marker),@"(?m)^hdr "+Regex.Escape(stamp)+@"\r?$");}
        catch(IOException){return true;}
    }
    bool BaseShadersCompiled()
    {
        // macOS draws with Metal, which makes its own cache as it plays: tools/shader_aot.py prepares Direct3D 11 / Vulkan
        // programs (fxc on Windows, vkd3d-shader on Linux) and has nothing to do there (#542).
        if(OperatingSystem.IsMacOS())return true;
        var p=RequireProject();string marker=p.PathIn("dump","shadercache","complete.txt"),header=p.PathIn("runtime","gpu_shader_cache.h");
        if(!File.Exists(marker)||!File.Exists(header))return false;
        string source=File.ReadAllText(header),text=File.ReadAllText(marker);
        var version=Regex.Match(source,@"#define SHADER_CACHE_VERSION (\d+)");
        if(!version.Success||!Regex.IsMatch(text,@"\bversion "+version.Groups[1].Value+@"\b"))return false;
        // An older SPIR-V version's files have other names (#330), so only this version's "spirv g<version>." (or its exact-f16 sibling) counts.
        var spv=Regex.Match(source,@"#define SHADER_CACHE_SPV_VERSION \(SHADER_CACHE_VERSION \* 100 \+ (\d+)\)");
        var exact=Regex.Match(source,@"#define SHADER_CACHE_SPV_EXACT_F16 (\d+)");
        int spvVer=spv.Success?int.Parse(version.Groups[1].Value)*100+int.Parse(spv.Groups[1].Value):0;
        string want=spv.Success?"\nspirv g"+spvVer+".":"\nspirv ";
        string? wantExact=spv.Success&&exact.Success?"\nspirv g"+(spvVer+int.Parse(exact.Groups[1].Value))+".":null;
        string renderer=Surface.GetSetting("renderer");
        // Auto may fall back from Vulkan to Direct3D 11: its programs must be this DXBC revision's too (#567),
        // so only an explicit Vulkan asks for the SPIR-V alone.
        bool hasGlslang=File.Exists(p.PathIn("build","ssbu_glslang.dll"))
            ||File.Exists(p.PathIn("build-linux","libssbu_glslang.so"))
            ||File.Exists(p.PathIn("build-linux","lib","libssbu_glslang.so"));
        if(renderer!="direct3d11"&&hasGlslang)
        {
            if(!text.Contains(want)&&(wantExact==null||!text.Contains(wantExact)))return false;
            if(renderer=="vulkan")return true;
        }
        var dxbc=Regex.Match(source,@"#define SHADER_CACHE_DXBC_VERSION \(SHADER_CACHE_VERSION \* 100 \+ (\d+)\)");
        return !dxbc.Success||Regex.IsMatch(text,@"(?m)^dxbc v"+(int.Parse(version.Groups[1].Value)*100+int.Parse(dxbc.Groups[1].Value))+@"\r?$");
    }
    bool ShadersCompiled()=>BaseShadersCompiled()&&!HdrShadersPending();
    async Task AskShaders()
    {
        if(_closed||_project?.IsBuilt!=true||ShadersDone()||Surface.HasPrompt||_shaderCancel!=null)return;
        // As the Windows launcher (LauncherForm.AskShadersIfNeeded): prepared in the background at low priority, not asked -
        // a player who answered "later" played with every shader made at its first draw (menus and first matches stutter).
        // tools/shader_aot.py pauses while the game runs and resumes where it stopped. OPENSMASH_SHADERS_AUTO=0: asked, as before.
        if(Environment.GetEnvironmentVariable("OPENSMASH_SHADERS_AUTO")!="0"){_=CompileShaders("low");return;}
        string priority=await Surface.ShowShaderPrompt();
        if(priority is "low" or "medium" or "high")_=CompileShaders(priority);
    }
    async Task CompileShaders(string priority)
    {
        if(_shaderCancel!=null||_closed)return;
        if(_project?.IsBuilt!=true){Surface.Alert("BUILD THE GAME FIRST","Finish installing the game before compiling shaders.");return;}
        var p=RequireProject();if(GameFilesMoved(p))return;
        using var cancel=new CancellationTokenSource();
        var done=new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        _shaderCancel=cancel;_shaderDone=done;Surface.ShaderActivity(true);
        try
        {
            string[] extra=BaseShadersCompiled()
                ?(HdrShadersPending()?["--hdr"]:WarmPending()?["--warm-only"]:[])
                :[];
            int exit=await ProcessRunner.Run(new Command(p.Python,[p.PathIn("tools","shader_aot.py"),"--priority",priority,..extra],p.Root),
                line=>Dispatcher.UIThread.Post(()=>
                {
                    if(!_closed&&ReferenceEquals(_shaderCancel,cancel))Surface.ShaderActivity(true,line);
                }),cancel.Token,logPath:p.PathIn("build","logs","shader_window.log"));
            if(exit!=0&&!_closed)Surface.Alert("SHADER COMPILE STOPPED","See build/logs/shader_window.log. The next start resumes completed work.");
        }
        catch(OperationCanceledException){}
        catch(Exception error){if(!_closed)Surface.Alert("SHADER COMPILE STOPPED",error.Message);}
        finally{_shaderCancel=null;_shaderDone=null;done.TrySetResult();Surface.ShaderActivity(false);}
    }
}
