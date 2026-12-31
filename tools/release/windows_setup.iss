; One file that installs bludcord on Windows, for the person who runs it and without an administrator.
;
;   ISCC /DVersion=0.1.0 /DStage=FOLDER /DOut=FOLDER windows_setup.iss
;
; FOLDER of Stage is what windows_package.py puts together. /DTry makes one with a name of its own, to try the setup
; on a computer where bludcord is installed.

#ifndef Version
  #error Say which version: /DVersion=0.1.0
#endif
#ifndef Stage
  #define Stage "..\..\dist\bludcord"
#endif
#ifndef Out
  #define Out "..\..\dist"
#endif
#ifdef Try
  #define Name "bludcord setup test"
  #define Id "bludcord-setup-test"
#else
  #define Name "bludcord"
  #define Id "bludcord"
#endif

[Setup]
AppId={#Id}
AppName={#Name}
AppVersion={#Version}
AppVerName={#Name} {#Version}
AppComments=A Discord client written in Blood. Not affiliated with Discord.
AppPublisher=bludcord
VersionInfoVersion={#Version}
DefaultDirName={localappdata}\Programs\{#Name}
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.18362
; Closing its window only puts bludcord beside the clock, so it is ended when the person agrees to that.
CloseApplications=force
CloseApplicationsFilter=*.exe,*.dll
RestartApplications=no
SetupIconFile=..\..\assets\icon\bludcord.ico
UninstallDisplayIcon={app}\bludcord.exe
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
OutputDir={#Out}
OutputBaseFilename={#StringChange(Name, " ", "-")}-{#Version}-setup

[Tasks]
Name: desktop; Description: "Put bludcord on the desktop"; Flags: unchecked

[InstallDelete]
; What earlier versions left: letters no longer used, and files that were renamed because they were in use.
Type: filesandordirs; Name: "{app}\fonts"
Type: files; Name: "{app}\*.old-*"

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\{#Name}"; Filename: "{app}\bludcord.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\{#Name}"; Filename: "{app}\bludcord.exe"; WorkingDir: "{app}"; Tasks: desktop

[Run]
Filename: "{app}\bludcord.exe"; Description: "Start bludcord"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent

[Code]
function IsProcessorFeaturePresent(Feature: DWORD): BOOL;
  external 'IsProcessorFeaturePresent@kernel32.dll stdcall';

function InitializeSetup: Boolean;
begin
  { PF_AVX2_INSTRUCTIONS_AVAILABLE }
  Result := IsProcessorFeaturePresent(40);
  if not Result then
    SuppressibleMsgBox('bludcord needs a processor with AVX2 (Intel from 2013, AMD from 2015).', mbError, MB_OK, IDOK);
end;

function FindWindowEx(Parent, After: HWND; ClassName: String; Title: Integer): HWND;
  external 'FindWindowExW@user32.dll stdcall uninstallonly';
function GetWindowThreadProcessId(Wnd: HWND; var Pid: DWORD): DWORD;
  external 'GetWindowThreadProcessId@user32.dll stdcall uninstallonly';

{ Asks the copy with this number to quit, as the menu of its icon beside the clock does. }
procedure AskToQuit(Pid: DWORD);
var
  Wnd: HWND;
  Owner: DWORD;
begin
  Wnd := FindWindowEx(0, 0, 'BludcordTrayWindow', 0);
  while Wnd <> 0 do begin
    Owner := 0;
    GetWindowThreadProcessId(Wnd, Owner);
    { WM_COMMAND with the number of Quit, TRAY_QUIT in pkg/desk/desk.blood }
    if Owner = Pid then PostMessage(Wnd, $0111, 4, 0);
    Wnd := FindWindowEx(0, Wnd, 'BludcordTrayWindow', 0);
  end;
end;

{ How many programs of this folder run. Each is asked to quit, or made to when Force is set. A bludcord that lies
  elsewhere is left alone. }
function StillRunning(Ask, Force: Boolean): Integer;
var
  Locator, Service, Found, One: Variant;
  I: Integer;
  Path, Folder: String;
begin
  Result := 0;
  Folder := AddBackslash(ExpandConstant('{app}'));
  Locator := CreateOleObject('WbemScripting.SWbemLocator');
  Service := Locator.ConnectServer('.', 'root\cimv2');
  Found := Service.ExecQuery('SELECT * FROM Win32_Process WHERE Name LIKE ''bludcord%'' AND ExecutablePath IS NOT NULL');
  for I := 0 to Found.Count - 1 do begin
    One := Found.ItemIndex(I);
    Path := One.ExecutablePath;
    if CompareText(ExtractFilePath(Path), Folder) = 0 then begin
      Result := Result + 1;
      if Ask then AskToQuit(One.ProcessId);
      if Force then One.Terminate(1);
    end;
  end;
end;

{ Windows does not remove a program that runs, so it is ended first: in order, or after five seconds by force. }
procedure EndRunning;
var
  I: Integer;
begin
  if StillRunning(True, False) = 0 then exit;
  for I := 1 to 20 do begin
    Sleep(250);
    if StillRunning(False, False) = 0 then exit;
  end;
  for I := 1 to 20 do begin
    try
      if StillRunning(False, True) = 0 then exit;
    except
      { It left between being found and being ended. }
      Log(GetExceptionMessage);
    end;
    Sleep(250);
  end;
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
begin
  if Step <> usUninstall then exit;
  try
    EndRunning;
  except
    Log('Could not end bludcord: ' + GetExceptionMessage);
  end;
end;
