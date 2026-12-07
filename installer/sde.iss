; SteamVR Desktop Enhance - Inno Setup script
; Build: iscc /DMyVersion=2.0.0 sde.iss
;
; Design notes:
;  * dxgi.dll and the ini are installed into the SteamVR directory but flagged
;    uninsneveruninstall: removal is handled by CurUninstallStepChanged so that a
;    third-party dxgi.dll can be restored from .orig.bak instead of deleted.
;  * All elevated components (service, scheduled task, HKLM whitelist) are created
;    once by this installer, so starting SteamVR never raises a UAC prompt.
;  * The three features are independent tasks; at least one must be selected.

#ifndef MyVersion
  #define MyVersion "2.0.0"
#endif

[Setup]
AppId={{9C4A1E77-3B2D-4F8A-9E51-6A2B7C0D5F13}
AppName=SteamVR Desktop Enhance
AppVersion={#MyVersion}
AppVerName=SteamVR Desktop Enhance {#MyVersion}
AppPublisher=SteamVR Desktop Enhance
AppComments=HDR colour correction, elevated-window input and optional UAC guard for the SteamVR desktop view.
DefaultDirName={autopf}\SteamVR Desktop Enhance
DefaultGroupName=SteamVR Desktop Enhance
DisableProgramGroupPage=yes
PrivilegesRequired=admin
OutputDir=..\dist
OutputBaseFilename=SteamVR-Desktop-Enhance-Setup-{#MyVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\sde_diag.exe
UninstallDisplayName=SteamVR Desktop Enhance
MinVersion=10.0.17763
; Do not use Inno's own "close applications" pass: it cannot close our service,
; the input helper or a running SteamVR, so it only produces an unresolvable
; "Setup was unable to automatically close all applications" dialog.
; PrepareToInstall stops these components explicitly instead.
CloseApplications=no
RestartApplications=no

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "zh"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[CustomMessages]
en.TaskGroup=Components:
en.TaskHdr=HDR colour correction for the desktop view (recommended)
en.TaskAdminInput=Allow the desktop view to control elevated windows
en.TaskUacGuard=Temporarily suppress UAC prompts while SteamVR is running (restored on exit)
en.OverviewTitle=Overview
en.OverviewSubtitle=What each component does
en.MsgNoTaskSelected=Please select at least one component.
en.MsgRegisteringService=Registering background service...

zh.TaskGroup=功能选择：
zh.TaskHdr=HDR 色彩修复（推荐）
zh.TaskAdminInput=允许桌面视图操作管理员窗口
zh.TaskUacGuard=SteamVR 运行期间临时抑制 UAC 提示（退出后自动还原）
zh.OverviewTitle=功能简介
zh.OverviewSubtitle=各组件的作用与系统影响
zh.MsgNoTaskSelected=请至少选择一个功能组件。
zh.MsgRegisteringService=正在注册后台服务...

[Tasks]
Name: "hdr"; Description: "{cm:TaskHdr}"; GroupDescription: "{cm:TaskGroup}"
Name: "admininput"; Description: "{cm:TaskAdminInput}"; GroupDescription: "{cm:TaskGroup}"
Name: "uacguard"; Description: "{cm:TaskUacGuard}"; GroupDescription: "{cm:TaskGroup}"; Flags: unchecked

[Files]
; Transparent proxy and configuration: destination resolved at runtime by DetectSteamVR
Source: "..\files\dxgi.dll"; DestDir: "{code:GetSteamVRBin}"; Flags: ignoreversion uninsneveruninstall; Tasks: hdr
Source: "..\files\steamvr_desktop_enhance.ini"; DestDir: "{code:GetSteamVRBin}"; Flags: onlyifdoesntexist uninsneveruninstall; Check: NeedsIni

; Elevated components (fixed under Program Files, not writable by users)
Source: "..\files\sde_input_helper.exe"; DestDir: "{app}"; Flags: ignoreversion; Tasks: admininput
Source: "..\files\sde_service.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\files\sde_diag.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "register_task.ps1"; DestDir: "{app}"; Flags: ignoreversion; Tasks: admininput
Source: "unregister_task.ps1"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
; Only an uninstall entry; the diagnostic tool is a command-line utility
Name: "{group}\卸载 SteamVR Desktop Enhance"; Filename: "{uninstallexe}"; Languages: zh
Name: "{group}\Uninstall SteamVR Desktop Enhance"; Filename: "{uninstallexe}"; Languages: en

[InstallDelete]
; Remove the diagnostic shortcut created by earlier builds
Type: files; Name: "{group}\诊断工具.lnk"

[Registry]
Root: HKLM; Subkey: "SOFTWARE\SteamVRDesktopEnhance"; ValueType: string; ValueName: "SteamVRBinDir"; ValueData: "{code:GetSteamVRBin}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\SteamVRDesktopEnhance"; ValueType: string; ValueName: "AllowedClientPath"; ValueData: "{code:GetClientExe}"
Root: HKLM; Subkey: "SOFTWARE\SteamVRDesktopEnhance"; ValueType: dword; ValueName: "UacGuardMode"; ValueData: "{code:GetUacMode}"

[Run]
Filename: "{app}\sde_service.exe"; Parameters: "install"; StatusMsg: "{cm:MsgRegisteringService}"; Flags: runhidden waituntilterminated; Tasks: uacguard

[UninstallRun]
Filename: "{app}\sde_service.exe"; Parameters: "uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveService"
Filename: "{app}\sde_service.exe"; Parameters: "task-remove"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveTask"

[Code]
var
  SteamVRBin: String;
  ClientExe: String;

function GetSteamVRBin(Param: String): String;
begin
  Result := SteamVRBin;
end;

function GetClientExe(Param: String): String;
begin
  Result := ClientExe;
end;

function GetUacMode(Param: String): String;
begin
  if WizardIsTaskSelected('uacguard') then
    Result := '1'
  else
    Result := '0';
end;

{ ---------------------------------------------------------------------------
  Localised messages. Multi-line text is assembled here rather than through
  custom messages, so that line breaks never depend on message-file escapes.
  --------------------------------------------------------------------------- }
function IsZh(): Boolean;
begin
  Result := ActiveLanguage = 'zh';
end;

function MsgSteamVRNotFound(): String;
begin
  if IsZh() then
    Result := '未能自动定位 SteamVR 安装目录。' + #13#10 + #13#10
              + '请先通过 Steam 安装 SteamVR，然后重新运行本安装程序。'
  else
    Result := 'SteamVR could not be located.' + #13#10 + #13#10
              + 'Please install SteamVR through Steam and run this installer again.';
end;

function MsgCannotReplace(const Path: String): String;
begin
  if IsZh() then
    Result := '以下文件仍被其他程序占用，无法替换：' + #13#10 + #13#10 + Path
              + #13#10 + #13#10
              + '请重启电脑后重新运行安装程序。'
  else
    Result := 'The following file is still in use and cannot be replaced:'
              + #13#10 + #13#10 + Path + #13#10 + #13#10
              + 'Please restart Windows and run this installer again.';
end;

function MsgSteamVRRunning(): String;
begin
  if IsZh() then
    Result := 'SteamVR 正在运行，必须先退出才能更新 dxgi.dll。' + #13#10 + #13#10
              + '点「是」自动关闭 SteamVR（vrserver / vrmonitor / vrcompositor）；'
              + '点「否」取消安装，稍后手动退出 SteamVR 再重试。'
  else
    Result := 'SteamVR is running and must be closed before dxgi.dll can be updated.'
              + #13#10 + #13#10
              + 'Click Yes to close SteamVR automatically (vrserver / vrmonitor / vrcompositor), '
              + 'or No to cancel and close it manually.';
end;

function MsgInstallCancelled(): String;
begin
  if IsZh() then
    Result := '安装已取消：请先退出 SteamVR，然后重新运行安装程序。'
  else
    Result := 'Installation cancelled. Please close SteamVR, then run this installer again.';
end;

function MsgTaskFailed(const Code: String): String;
begin
  if IsZh() then
    Result := '「允许桌面视图操作管理员窗口」所需的计划任务注册失败（代码 ' + Code + '）。'
              + #13#10 + #13#10 + '其余组件已安装完成，可重新运行本安装程序修复该任务。'
  else
    Result := 'The scheduled task required by "Allow the desktop view to control elevated '
              + 'windows" could not be registered (code ' + Code + ').' + #13#10 + #13#10
              + 'All other components were installed. Run this installer again to repair the task.';
end;

function MsgUninstallSteamVRRunning(): String;
begin
  if IsZh() then
    Result := 'SteamVR 正在运行，需要先退出才能移除 dxgi.dll。' + #13#10 + #13#10
              + '点「是」自动关闭 SteamVR；点「否」跳过（dxgi.dll 将保留，可稍后手动删除）。'
  else
    Result := 'SteamVR is running and must be closed before dxgi.dll can be removed.'
              + #13#10 + #13#10
              + 'Click Yes to close it automatically, or No to skip '
              + '(dxgi.dll will be left in place).';
end;

{ The ini carries the runtime switches of both the proxy and the input helper. }
function NeedsIni(): Boolean;
begin
  Result := WizardIsTaskSelected('hdr') or WizardIsTaskSelected('admininput');
end;

function ReplaceSlash(const S: String): String;
var
  I: Integer;
begin
  Result := S;
  for I := 1 to Length(Result) do
    if Result[I] = '/' then
      Result[I] := '\';
end;

function TrySteamVRBin(const Dir: String): Boolean;
begin
  Result := FileExists(AddBackslash(Dir) + 'vrdashboard.exe');
  if Result then
  begin
    SteamVRBin := Dir;
    ClientExe := AddBackslash(Dir) + 'vrdashboard.exe';
  end;
end;

function DetectSteamVR(): Boolean;
var
  SteamPath: String;
  Drives: array[0..5] of String;
  I: Integer;
  Base: String;
begin
  Result := False;

  if RegQueryStringValue(HKCU, 'Software\Valve\Steam', 'SteamPath', SteamPath) then
  begin
    SteamPath := ReplaceSlash(SteamPath);
    if TrySteamVRBin(AddBackslash(SteamPath) + 'steamapps\common\SteamVR\bin\win64') then
    begin
      Result := True;
      Exit;
    end;
  end;

  Drives[0] := 'C:';
  Drives[1] := 'D:';
  Drives[2] := 'E:';
  Drives[3] := 'F:';
  Drives[4] := 'G:';
  Drives[5] := 'H:';

  for I := 0 to 5 do
  begin
    if not DirExists(Drives[I] + '\') then
      Continue;

    Base := Drives[I] + '\Program Files (x86)\Steam\steamapps\common\SteamVR\bin\win64';
    if TrySteamVRBin(Base) then begin Result := True; Exit; end;

    Base := Drives[I] + '\Steam\steamapps\common\SteamVR\bin\win64';
    if TrySteamVRBin(Base) then begin Result := True; Exit; end;

    Base := Drives[I] + '\SteamLibrary\steamapps\common\SteamVR\bin\win64';
    if TrySteamVRBin(Base) then begin Result := True; Exit; end;
  end;
end;

function FileContains(const FileName: String; const Needle: AnsiString): Boolean;
var
  FS: TFileStream;
  Buf: AnsiString;
begin
  Result := False;
  try
    FS := TFileStream.Create(FileName, fmOpenRead or fmShareDenyNone);
    try
      SetLength(Buf, FS.Size);
      if FS.Size > 0 then
      begin
        FS.ReadBuffer(Buf[1], FS.Size);
        Result := Pos(Needle, Buf) > 0;
      end;
    finally
      FS.Free;
    end;
  except
    Result := False;
  end;
end;

function InitializeSetup(): Boolean;
begin
  Result := True;
  if not DetectSteamVR() then
  begin
    MsgBox(MsgSteamVRNotFound(), mbError, MB_OK);
    Result := False;
  end;
end;

{ ---------------------------------------------------------------------------
  Overview page: one short paragraph per component, in the active language.
  --------------------------------------------------------------------------- }
procedure BuildOverview(var Text: String);
begin
  if ActiveLanguage = 'zh' then
    Text :=
      'SteamVR Desktop Enhance 为 SteamVR 桌面视图补充三项独立能力，可按需勾选。' + #13#10 + #13#10 +
      '1. HDR 色彩修复' + #13#10 +
      '   显示器开启 Windows HDR 后，SteamVR 原生桌面视图未做色调映射，画面会过曝发白。' + #13#10 +
      '   本组件以透明代理 dxgi.dll 接管桌面捕获：改用 FP16 scRGB 采集，经 BT.2390 色调' + #13#10 +
      '   映射与广色域压缩后输出正常的 SDR 画面。仅在 vrdashboard.exe 内生效，其余进程' + #13#10 +
      '   与全部 VR 游戏透传系统原版 dxgi.dll。' + #13#10 + #13#10 +
      '2. 允许桌面视图操作管理员窗口' + #13#10 +
      '   Windows UIPI 禁止普通权限进程向管理员窗口发送输入，因此桌面视图点不动任务管理器、' + #13#10 +
      '   管理员命令行等窗口。本组件安装一个高完整性输入辅助进程，仅在目标窗口属于管理员' + #13#10 +
      '   级别时转发输入；普通窗口仍走系统原生路径，行为与延迟不变。' + #13#10 + #13#10 +
      '3. SteamVR 运行期间临时抑制 UAC 提示' + #13#10 +
      '   后台服务在 SteamVR 启动时暂时关闭提权提示，SteamVR 退出后自动还原为进入前的设置' + #13#10 +
      '   （原值持久化保存，服务异常重启也会补还原）。不修改 EnableLUA，也不需要重启。' + #13#10 + #13#10 +
      '安装程序不会修改 SteamVR 的任何原版文件；卸载时会移除全部组件，并还原安装前存在的' + #13#10 +
      '第三方 dxgi.dll。'
  else
    Text :=
      'SteamVR Desktop Enhance adds three independent capabilities to the SteamVR desktop view.' + #13#10 +
      'Select the ones you need.' + #13#10 + #13#10 +
      '1. HDR colour correction' + #13#10 +
      '   With Windows HDR enabled, the native desktop view captures the desktop without tone' + #13#10 +
      '   mapping, which makes it look washed out. This component takes over desktop capture' + #13#10 +
      '   through a transparent dxgi.dll proxy: it captures FP16 scRGB and applies BT.2390 tone' + #13#10 +
      '   mapping plus gamut compression before handing back a normal SDR image. It is active' + #13#10 +
      '   only inside vrdashboard.exe; every other process and all VR games load the original' + #13#10 +
      '   system dxgi.dll.' + #13#10 + #13#10 +
      '2. Allow the desktop view to control elevated windows' + #13#10 +
      '   Windows UIPI blocks input from medium-integrity processes to elevated windows, so the' + #13#10 +
      '   desktop view cannot click Task Manager or an elevated console. This component installs' + #13#10 +
      '   a high-integrity input helper and forwards input only when the target window is elevated;' + #13#10 +
      '   normal windows keep using the native path with unchanged behaviour and latency.' + #13#10 + #13#10 +
      '3. Temporarily suppress UAC prompts while SteamVR is running' + #13#10 +
      '   A background service disables the elevation prompt when SteamVR starts and restores the' + #13#10 +
      '   exact previous setting when SteamVR exits (the original value is persisted, so a service' + #13#10 +
      '   restart still restores it). EnableLUA is never touched and no reboot is required.' + #13#10 + #13#10 +
      'No original SteamVR file is modified. Uninstalling removes every component and restores a' + #13#10 +
      'third-party dxgi.dll if one existed before installation.';
end;

procedure InitializeWizard();
var
  Page: TWizardPage;
  Memo: TNewMemo;
  Text: String;
begin
  Page := CreateCustomPage(wpWelcome,
    ExpandConstant('{cm:OverviewTitle}'),
    ExpandConstant('{cm:OverviewSubtitle}'));

  Memo := TNewMemo.Create(Page);
  Memo.Parent := Page.Surface;
  Memo.Left := 0;
  Memo.Top := 0;
  Memo.Width := Page.SurfaceWidth;
  Memo.Height := Page.SurfaceHeight;
  Memo.ReadOnly := True;
  Memo.ScrollBars := ssVertical;
  Memo.WordWrap := True;
  Memo.Color := clWindow;
  Memo.Font.Size := 9;

  BuildOverview(Text);
  Memo.Text := Text;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = wpSelectTasks) and
     (not WizardIsTaskSelected('hdr')) and
     (not WizardIsTaskSelected('admininput')) and
     (not WizardIsTaskSelected('uacguard')) then
  begin
    MsgBox(ExpandConstant('{cm:MsgNoTaskSelected}'), mbError, MB_OK);
    Result := False;
  end;
end;

procedure KillProcess(const ExeName: String);
var
  Code: Integer;
begin
  Exec(ExpandConstant('{sysnative}\taskkill.exe'), '/F /IM ' + ExeName, '',
       SW_HIDE, ewWaitUntilTerminated, Code);
end;

procedure RunQuiet(const FileName, Params: String);
var
  Code: Integer;
begin
  Exec(FileName, Params, '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

{ Can this file be opened for exclusive write? Files mapped as images (exe/dll)
  in a running process refuse it, which is exactly what we need to detect. }
function CanWriteFile(const FileName: String): Boolean;
var
  FS: TFileStream;
begin
  Result := False;
  try
    FS := TFileStream.Create(FileName, fmOpenReadWrite or fmShareExclusive);
    try
      Result := True;
    finally
      FS.Free;
    end;
  except
    Result := False;
  end;
end;

procedure StopSteamVRProcesses();
begin
  { vrdashboard is restarted on demand by SteamVR; the others are its main processes. }
  KillProcess('vrdashboard.exe');
  KillProcess('vrwebhelper.exe');
  KillProcess('vrmonitor.exe');
  KillProcess('vrcompositor.exe');
  KillProcess('vrserver.exe');
  Sleep(3000);
end;

{ Release every file lock before the copy phase. A non-empty result aborts setup. }
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Dst: String;
  Attempts: Integer;
begin
  Result := '';
  NeedsRestart := False;

  { 1) Our own resident components: a mapped service image silently blocks overwrite. }
  RunQuiet(ExpandConstant('{app}\sde_service.exe'), 'task-remove');
  RunQuiet(ExpandConstant('{sys}\sc.exe'), 'stop SteamVRDesktopEnhance');
  Sleep(2000);
  KillProcess('sde_service.exe');
  KillProcess('sde_input_helper.exe');
  KillProcess('sde_diag.exe');

  { 2) The desktop view maps dxgi.dll, so it has to exit first. }
  KillProcess('vrdashboard.exe');

  { 3) If a SteamVR main process still holds dxgi.dll, offer to close it. }
  Dst := AddBackslash(SteamVRBin) + 'dxgi.dll';
  Attempts := 0;
  while FileExists(Dst) and (not CanWriteFile(Dst)) do
  begin
    Inc(Attempts);
    if Attempts > 4 then
    begin
      Result := MsgCannotReplace(Dst);
      Exit;
    end;

    if WizardSilent() then
      StopSteamVRProcesses()
    else if MsgBox(MsgSteamVRRunning(),
                   mbConfirmation, MB_YESNO) = IDYES then
      StopSteamVRProcesses()
    else
    begin
      Result := MsgInstallCancelled();
      Exit;
    end;
  end;
end;

procedure RegisterInputTask();
var
  Code: Integer;
begin
  Code := -1;
  if not Exec(ExpandConstant('{app}\sde_service.exe'), 'task-install', '',
              SW_HIDE, ewWaitUntilTerminated, Code) then
    Code := -2;

  if Code <> 0 then
  begin
    if not WizardSilent() then
      MsgBox(MsgTaskFailed(IntToStr(Code)), mbError, MB_OK);
  end;
end;

procedure UnregisterInputTask();
var
  Code: Integer;
begin
  Exec(ExpandConstant('{app}\sde_service.exe'), 'task-remove', '',
       SW_HIDE, ewWaitUntilTerminated, Code);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Dst, Bak: String;
begin
  if CurStep = ssInstall then
  begin
    { Occupants were already released in PrepareToInstall; only the backup remains. }
    if WizardIsTaskSelected('hdr') then
    begin
      Dst := AddBackslash(SteamVRBin) + 'dxgi.dll';
      Bak := Dst + '.orig.bak';
      if FileExists(Dst) and (not FileExists(Bak)) then
      begin
        { Back up only foreign dxgi.dll files; an older build of our own proxy must
          not be restored later, otherwise uninstall would roll back to a stale version. }
        if not FileContains(Dst, 'STEAMVR_HDR_PROXY_FORCE') then
          CopyFile(Dst, Bak, False);
      end;
    end;
  end
  else if CurStep = ssPostInstall then
  begin
    { Migrate from 1.x (SteamVR-Desktop-HDR-Fix): drop the old task, directory and key. }
    RunQuiet(ExpandConstant('{sysnative}\schtasks.exe'),
             '/delete /tn "SteamVRHdrFixInputHelper" /f');
    KillProcess('vrdashboard_input_helper.exe');
    DelTree(ExpandConstant('{commonpf}\SteamVR-HDR-Fix'), True, True, True);
    RegDeleteKeyIncludingSubkeys(HKLM, 'SOFTWARE\SteamVRHdrFix');

    if WizardIsTaskSelected('admininput') then
      RegisterInputTask()
    else
      UnregisterInputTask();

    { [Run] registers the service only when the UAC guard is selected; make sure a
      previously installed service is removed when the user deselects it now. }
    if not WizardIsTaskSelected('uacguard') then
      RunQuiet(ExpandConstant('{app}\sde_service.exe'), 'uninstall');
  end;
end;

function InitializeUninstall(): Boolean;
begin
  RegQueryStringValue(HKLM, 'SOFTWARE\SteamVRDesktopEnhance', 'SteamVRBinDir', SteamVRBin);
  Result := True;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Dst, Bak, Ini: String;
begin
  if CurUninstallStep = usUninstall then
  begin
    if SteamVRBin = '' then
      RegQueryStringValue(HKLM, 'SOFTWARE\SteamVRDesktopEnhance', 'SteamVRBinDir', SteamVRBin);

    if SteamVRBin <> '' then
    begin
      KillProcess('vrdashboard.exe');

      Dst := AddBackslash(SteamVRBin) + 'dxgi.dll';

      if FileExists(Dst) and (not CanWriteFile(Dst)) then
      begin
        if MsgBox(MsgUninstallSteamVRRunning(),
                  mbConfirmation, MB_YESNO) = IDYES then
          StopSteamVRProcesses();
      end;

      Bak := Dst + '.orig.bak';
      if FileExists(Bak) then
      begin
        CopyFile(Bak, Dst, False);
        DeleteFile(Bak);
      end
      else if FileContains(Dst, 'STEAMVR_HDR_PROXY_FORCE') then
        { Delete only our own proxy; a foreign dxgi.dll must survive the uninstall. }
        DeleteFile(Dst);

      Ini := AddBackslash(SteamVRBin) + 'steamvr_desktop_enhance.ini';
      DeleteFile(Ini);
    end;
  end;
end;
