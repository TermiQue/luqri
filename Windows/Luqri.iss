#if Architecture == "x64"
  #define WinArchitecture "x64compatible"
#elif Architecture == "arm64"
  #define WinArchitecture "arm64"
#else
  #error Unsupported Luqri architecture
#endif

[Setup]
AppId={{9A384458-00F3-47D6-B675-ADDB4DD28B28}
AppName=Luqri
AppVersion={#Version}
AppPublisher=Luqri
DefaultDirName={localappdata}\Programs\Luqri
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed={#WinArchitecture}
ArchitecturesInstallIn64BitMode={#WinArchitecture}
MinVersion=10.0.15063
CloseApplications=force
SetupIconFile=Luqri.ico
UninstallDisplayName=Luqri
UninstallDisplayIcon={app}\Luqri.exe
VersionInfoVersion={#Version}.0
VersionInfoProductName=Luqri
VersionInfoDescription=Luqri Setup
WizardStyle=modern
OutputBaseFilename=Luqri-Setup-{#Version}-Windows-{#Architecture}
Compression=lzma2/ultra64
SolidCompression=yes

[Languages]
#if FileExists(AddBackslash(CompilerPath) + "Languages\ChineseSimplified.isl")
Name: "chinesesimp"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
#elif FileExists(AddBackslash(SourcePath) + "ChineseSimplified.isl")
Name: "chinesesimp"; MessagesFile: "ChineseSimplified.isl"
#endif
Name: "english"; MessagesFile: "compiler:Default.isl"

[InstallDelete]
Type: files; Name: "{app}\*.old"
Type: files; Name: "{app}\*.new"

[UninstallDelete]
Type: files; Name: "{app}\.installed"
Type: files; Name: "{app}\*.old"
Type: files; Name: "{app}\*.new"

[Files]
Source: "{#ExePath}"; DestDir: "{app}"; DestName: "Luqri.exe"; Flags: ignoreversion
Source: "Lucide-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Luqri"; Filename: "{app}\Luqri.exe"; WorkingDir: "{app}"

[Run]
Filename: "{app}\Luqri.exe"; Description: "{cm:LaunchProgram,Luqri}"; Flags: nowait postinstall skipifsilent
Filename: "{app}\Luqri.exe"; Parameters: "--startup"; Flags: nowait postinstall skipifnotsilent; Check: IsSilentHotUpdateOnly
Filename: "{app}\Luqri.exe"; Parameters: "--startup --notify-updated"; Flags: nowait postinstall skipifnotsilent; Check: IsManualHotUpdateWithNotify

[Code]
const
  WM_CLOSE_MSG = $0010;
  LUQRI_MUTEX = 'Local\Luqri.Windows';

function IsSilentHotUpdateOnly(): Boolean;
begin
  Result := (ExpandConstant('{param:LUQRI_HOTUPDATE|0}') = '1') and
            (ExpandConstant('{param:LUQRI_NOTIFY_UPDATED|0}') <> '1');
end;

function IsManualHotUpdateWithNotify(): Boolean;
begin
  Result := (ExpandConstant('{param:LUQRI_HOTUPDATE|0}') = '1') and
            (ExpandConstant('{param:LUQRI_NOTIFY_UPDATED|0}') = '1');
end;

procedure StopRunningLuqri();
var
  Wnd: HWND;
  WaitStep: Integer;
  ResultCode: Integer;
begin
  if not CheckForMutexes(LUQRI_MUTEX) then
    Exit;

  Wnd := FindWindowByClassName('Luqri.ResidentHostWindow');
  if Wnd <> 0 then
  begin
    PostMessage(Wnd, WM_CLOSE_MSG, 0, 0);
    for WaitStep := 1 to 12 do
    begin
      Sleep(150);
      if not CheckForMutexes(LUQRI_MUTEX) then
        Exit;
    end;
  end;

  if CheckForMutexes(LUQRI_MUTEX) then
  begin
    Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /T /IM Luqri.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
    for WaitStep := 1 to 10 do
    begin
      if not CheckForMutexes(LUQRI_MUTEX) then
        Break;
      Sleep(100);
    end;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopRunningLuqri();
  Result := '';
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    SaveStringToFile(ExpandConstant('{app}\.installed'), '{#Version}' + #13#10, False);
  end;
end;

function InitializeUninstall(): Boolean;
begin
  StopRunningLuqri();
  Result := True;
end;

procedure RemoveStartupShortcutIfMatchingApp();
var
  LnkPath: String;
  AppExePath: String;
  WshShell: Variant;
  ShortcutObj: Variant;
  TargetPath: String;
begin
  LnkPath := ExpandConstant('{userstartup}\Luqri.lnk');
  if not FileExists(LnkPath) then
    Exit;

  AppExePath := ExpandConstant('{app}\Luqri.exe');
  try
    WshShell := CreateOleObject('WScript.Shell');
    ShortcutObj := WshShell.CreateShortcut(LnkPath);
    TargetPath := ShortcutObj.TargetPath;
    if CompareText(TargetPath, AppExePath) = 0 then
      DeleteFile(LnkPath);
  except
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
  begin
    RemoveStartupShortcutIfMatchingApp();
  end;
end;
