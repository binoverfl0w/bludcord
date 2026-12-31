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
