; Built by package-windows.ps1. Installs for the current user only, so no administrator is needed.
; The virtual camera is left out: registering it needs an administrator and would replace the one of OBS Studio.
[Setup]
AppId={{3C9D41E2-8A57-4F6B-A1D0-6E2B94C7F538}
AppName=Castcloak
AppVersion={#Version}
AppPublisher=Castcloak
AppPublisherURL=https://castcloak.github.io
AppSupportURL=https://castcloak.github.io
DefaultDirName={localappdata}\Programs\Castcloak
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
OutputDir={#Output}
OutputBaseFilename=Castcloak-{#Version}-windows-x64-setup
SetupIconFile=..\frontend\cmake\windows\obs-studio.ico
UninstallDisplayIcon={app}\bin\64bit\obs64.exe
VersionInfoVersion=0.1.0.{#Build}
VersionInfoProductTextVersion={#Version}
WizardStyle=modern dynamic
Compression=lzma2/max
SolidCompression=yes
LZMANumBlockThreads=4

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "ko"; MessagesFile: "compiler:Languages\Korean.isl"

[CustomMessages]
en.StillRunning=Castcloak is still running. Close it and try again.
ko.StillRunning=Castcloak가 아직 실행 중입니다. 종료한 뒤 다시 시도하세요.
en.Runtime=Installing the Microsoft Visual C++ runtime...
ko.Runtime=Microsoft Visual C++ 런타임을 설치하는 중...
en.RuntimeFailed=The Microsoft Visual C++ runtime could not be installed. Castcloak will show a download link when it starts.
ko.RuntimeFailed=Microsoft Visual C++ 런타임을 설치하지 못했습니다. Castcloak를 시작하면 내려받기 링크가 나옵니다.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Castcloak"; Filename: "{app}\bin\64bit\obs64.exe"; WorkingDir: "{app}\bin\64bit"
Name: "{autodesktop}\Castcloak"; Filename: "{app}\bin\64bit\obs64.exe"; WorkingDir: "{app}\bin\64bit"; Tasks: desktopicon

[Run]
Filename: "{app}\bin\64bit\obs64.exe"; WorkingDir: "{app}\bin\64bit"; Description: "{cm:LaunchProgram,Castcloak}"; Flags: nowait postinstall skipifsilent
Filename: "{app}\bin\64bit\obs64.exe"; WorkingDir: "{app}\bin\64bit"; Flags: nowait; Check: Relaunch

[Code]
const
  RunningMutex = 'CastcloakCore';

function HasSwitch(const Name: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), Name) = 0 then
      Result := True;
end;

function Relaunch: Boolean;
begin
  Result := HasSwitch('/RELAUNCH');
end;

// The updater starts this program and then closes the app, which can take a while.
function InitializeSetup: Boolean;
var
  Waited: Integer;
begin
  Waited := 0;
  while CheckForMutexes(RunningMutex) and Relaunch and (Waited < 60) do
  begin
    Sleep(1000);
    Waited := Waited + 1;
  end;
  Result := not CheckForMutexes(RunningMutex);
  if not Result then
    SuppressibleMsgBox(CustomMessage('StillRunning'), mbError, MB_OK, IDOK);
end;

function InitializeUninstall: Boolean;
begin
  Result := not CheckForMutexes(RunningMutex);
  if not Result then
    SuppressibleMsgBox(CustomMessage('StillRunning'), mbError, MB_OK, IDOK);
end;

// The mutex goes away before the process does, and a running program cannot be replaced.
function InUse(const Path: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if FileExists(Path) then
    try
      Stream := TFileStream.Create(Path, fmOpenReadWrite or fmShareExclusive);
      Stream.Free;
    except
      Result := True;
    end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Waited: Integer;
begin
  Result := '';
  for Waited := 1 to 30 do
  begin
    if not InUse(ExpandConstant('{app}\bin\64bit\obs64.exe')) and
       not InUse(ExpandConstant('{app}\bin\64bit\castcloak-scan.exe')) then
      exit;
    Sleep(1000);
  end;
  Result := CustomMessage('StillRunning');
end;

function RuntimeMissing: Boolean;
var
  Minor: Cardinal;
begin
  Result := not RegQueryDWordValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\X64', 'Minor', Minor)
    or (Minor < {#RuntimeMinor});
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
  Done: Boolean;
begin
  if (CurStep <> ssPostInstall) or not RuntimeMissing then
    exit;
  WizardForm.StatusLabel.Caption := CustomMessage('Runtime');
  Done := False;
  try
    DownloadTemporaryFile('https://aka.ms/vc14/vc_redist.x64.exe', 'vc_redist.x64.exe', '', nil);
    Done := ShellExec('', ExpandConstant('{tmp}\vc_redist.x64.exe'), '/install /passive /norestart', '',
      SW_SHOW, ewWaitUntilTerminated, Code) and ((Code = 0) or (Code = 3010) or (Code = 1638));
  except
    Log(GetExceptionMessage);
  end;
  if not Done then
    SuppressibleMsgBox(CustomMessage('RuntimeFailed'), mbInformation, MB_OK, IDOK);
end;
