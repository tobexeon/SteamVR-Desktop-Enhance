; SteamVR Desktop Enhance - Inno Setup 安装脚本
; 编译：iscc /DMyVersion=2.0.0 sde.iss
;
; 设计要点：
;  * dxgi.dll 与 ini 装进 SteamVR 目录，但标记 uninsneveruninstall —— 卸载时由
;    CurUninstallStepChanged 自己决定「还原第三方备份」还是「删除」，避免 Inno
;    在还原之后又把文件删掉。
;  * 所有提权组件（服务、计划任务、HKLM 白名单）由安装程序以管理员身份一次性装好，
;    之后用户开 SteamVR 不会再遇到任何 UAC 提示。

#ifndef MyVersion
  #define MyVersion "2.0.0"
#endif

[Setup]
AppId={{9C4A1E77-3B2D-4F8A-9E51-6A2B7C0D5F13}
AppName=SteamVR Desktop Enhance
AppVersion={#MyVersion}
AppVerName=SteamVR Desktop Enhance {#MyVersion}
AppPublisher=SteamVR Desktop Enhance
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
; 不使用 Inno 自带的「关闭占用文件的应用程序」检测：它关不掉我们的服务和
; 正在运行的 SteamVR，只会弹出「安装程序无法自动关闭所有应用程序」并卡住。
; 改由 PrepareToInstall 精确停服务、杀辅助进程、必要时提示退出 SteamVR。
CloseApplications=no
RestartApplications=no

[Languages]
Name: "zh"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[Tasks]
Name: "admininput"; Description: "启用「桌面视图操作管理员窗口」（安装输入辅助进程，登录自启）"; GroupDescription: "功能选择："
Name: "uacguard"; Description: "SteamVR 运行期间临时抑制 UAC 提权提示（SteamVR 退出后自动还原原设置）"; GroupDescription: "功能选择："; Flags: unchecked

[Files]
; 透明代理与配置：目标目录在运行时由 DetectSteamVR 决定
Source: "..\files\dxgi.dll"; DestDir: "{code:GetSteamVRBin}"; Flags: ignoreversion uninsneveruninstall
Source: "..\files\steamvr_desktop_enhance.ini"; DestDir: "{code:GetSteamVRBin}"; Flags: onlyifdoesntexist uninsneveruninstall

; 提权组件（固定在 Program Files，用户不可写）
Source: "..\files\sde_input_helper.exe"; DestDir: "{app}"; Flags: ignoreversion; Tasks: admininput
Source: "..\files\sde_service.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\files\sde_diag.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "register_task.ps1"; DestDir: "{app}"; Flags: ignoreversion; Tasks: admininput
Source: "unregister_task.ps1"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
; 只有卸载入口；诊断工具是排错用的命令行程序，不占开始菜单
Name: "{group}\卸载 SteamVR Desktop Enhance"; Filename: "{uninstallexe}"

[InstallDelete]
; 清理早期版本留下的「诊断工具」快捷方式
Type: files; Name: "{group}\诊断工具.lnk"

[Registry]
Root: HKLM; Subkey: "SOFTWARE\SteamVRDesktopEnhance"; ValueType: string; ValueName: "SteamVRBinDir"; ValueData: "{code:GetSteamVRBin}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\SteamVRDesktopEnhance"; ValueType: string; ValueName: "AllowedClientPath"; ValueData: "{code:GetClientExe}"
Root: HKLM; Subkey: "SOFTWARE\SteamVRDesktopEnhance"; ValueType: dword; ValueName: "UacGuardMode"; ValueData: "{code:GetUacMode}"

[Run]
Filename: "{app}\sde_service.exe"; Parameters: "install"; StatusMsg: "正在注册后台服务..."; Flags: runhidden waituntilterminated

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
    MsgBox('未能自动定位 SteamVR 安装目录。' + #13#10 + #13#10 +
           '请先通过 Steam 安装 SteamVR，确认它位于默认位置后再运行本安装程序。',
           mbError, MB_OK);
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

// 能不能独占写入这个文件？正在被进程映射的 exe/dll 会拒绝，正是我们要探测的。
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
  // vrdashboard 关掉无害，SteamVR 会按需重新拉起；其余三个是主进程。
  KillProcess('vrdashboard.exe');
  KillProcess('vrwebhelper.exe');
  KillProcess('vrmonitor.exe');
  KillProcess('vrcompositor.exe');
  KillProcess('vrserver.exe');
  Sleep(3000);
end;

// 在文件拷贝之前把一切占用者清掉。返回非空字符串 = 中止安装。
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Dst: String;
  Attempts: Integer;
begin
  Result := '';
  NeedsRestart := False;

  // 1) 先摘掉我们自己的常驻组件：服务映像被锁住时覆盖会静默失败
  RunQuiet(ExpandConstant('{app}\sde_service.exe'), 'task-remove');
  RunQuiet(ExpandConstant('{sys}\sc.exe'), 'stop SteamVRDesktopEnhance');
  Sleep(2000);
  KillProcess('sde_service.exe');
  KillProcess('sde_input_helper.exe');
  KillProcess('sde_diag.exe');

  // 2) 桌面视图持有 dxgi.dll 的映像映射，必须先退出
  KillProcess('vrdashboard.exe');

  // 3) SteamVR 主进程若还开着，dxgi.dll 依然被锁，问用户要不要一起关
  Dst := AddBackslash(SteamVRBin) + 'dxgi.dll';
  Attempts := 0;
  while FileExists(Dst) and (not CanWriteFile(Dst)) do
  begin
    Inc(Attempts);
    if Attempts > 4 then
    begin
      Result := '无法替换以下文件，它仍被其他程序占用：' + #13#10 + Dst + #13#10 + #13#10 +
                '请重启电脑后重新运行安装程序。';
      Exit;
    end;

    if WizardSilent() then
      StopSteamVRProcesses()
    else if MsgBox('SteamVR 正在运行，必须先退出才能更新 dxgi.dll。' + #13#10 + #13#10 +
                   '点「是」由安装程序自动关闭 SteamVR（vrserver / vrmonitor / vrcompositor），' +
                   '点「否」取消安装，稍后手动退出 SteamVR 再重试。',
                   mbConfirmation, MB_YESNO) = IDYES then
      StopSteamVRProcesses()
    else
    begin
      Result := '安装已取消：请先退出 SteamVR，然后重新运行安装程序。';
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
      MsgBox('「桌面视图操作管理员窗口」所需的计划任务注册失败（代码 ' + IntToStr(Code) + '）。' + #13#10 + #13#10 +
             '其余功能已安装完成。可稍后重新运行本安装程序修复该任务。',
             mbError, MB_OK);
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
    // 占用者已在 PrepareToInstall 里清干净，这里只做第三方 dxgi 的备份
    Dst := AddBackslash(SteamVRBin) + 'dxgi.dll';
    Bak := Dst + '.orig.bak';
    if FileExists(Dst) and (not FileExists(Bak)) then
    begin
      // 只备份「不是我们自己的」dxgi.dll；旧版代理不需要备份，
      // 否则卸载时会把过期版本还原回去。
      if not FileContains(Dst, 'STEAMVR_HDR_PROXY_FORCE') then
        CopyFile(Dst, Bak, False);
    end;
  end
  else if CurStep = ssPostInstall then
  begin
    // 从 1.x（SteamVR-Desktop-HDR-Fix）迁移：清掉旧任务、旧目录、旧注册表键
    RunQuiet(ExpandConstant('{sysnative}\schtasks.exe'),
             '/delete /tn "SteamVRHdrFixInputHelper" /f');
    KillProcess('vrdashboard_input_helper.exe');
    DelTree(ExpandConstant('{commonpf}\SteamVR-HDR-Fix'), True, True, True);
    RegDeleteKeyIncludingSubkeys(HKLM, 'SOFTWARE\SteamVRHdrFix');

    if WizardIsTaskSelected('admininput') then
      RegisterInputTask()
    else
      UnregisterInputTask();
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

      // 主进程还开着时 dxgi.dll 被锁定，删/还原都会失败
      if FileExists(Dst) and (not CanWriteFile(Dst)) then
      begin
        if MsgBox('SteamVR 正在运行，需要先退出才能移除 dxgi.dll。' + #13#10 + #13#10 +
                  '点「是」自动关闭 SteamVR，点「否」跳过（dxgi.dll 将保留，可稍后手动删除）。',
                  mbConfirmation, MB_YESNO) = IDYES then
          StopSteamVRProcesses();
      end;

      Bak := Dst + '.orig.bak';
      if FileExists(Bak) then
      begin
        CopyFile(Bak, Dst, False);
        DeleteFile(Bak);
      end
      else
        DeleteFile(Dst);

      Ini := AddBackslash(SteamVRBin) + 'steamvr_desktop_enhance.ini';
      DeleteFile(Ini);
    end;
  end;
end;
