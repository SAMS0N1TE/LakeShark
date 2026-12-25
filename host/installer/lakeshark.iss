#define AppVersion "3.7.0"
; ISCC /DTRIAL: a second copy beside the installed one, for smoke_test.py. Its
; own id and Start Menu folder, so removing it leaves the real program alone.
#ifdef TRIAL
#define AppGuid "{{A5C91551-8E2E-48F2-AC5E-1D24866D86F0}"
#define AppTitle "LakeShark trial"
#else
#define AppGuid "{{A5C91551-8E2E-48F2-AC5E-1D24866D8681}"
#define AppTitle "LakeShark"
#endif

[Setup]
AppId={#AppGuid}
AppName={#AppTitle}
AppVersion={#AppVersion}
AppVerName={#AppTitle} {#AppVersion}
AppPublisher=Terminal Bay
VersionInfoVersion=3.7.0.0
DefaultDirName={localappdata}\Programs\{#AppTitle}
DefaultGroupName={#AppTitle}
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=commandline
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\..\build_installer
#ifdef TRIAL
OutputBaseFilename=LakeShark-Trial-{#AppVersion}
#else
OutputBaseFilename=LakeShark-Setup-{#AppVersion}
#endif
SetupIconFile=..\..\build_app\LakeShark.ico
UninstallDisplayIcon={app}\LakeShark.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
DisableProgramGroupPage=yes
CloseApplications=yes

[Tasks]
Name: "desktopicon"; Description: "Create desktop shortcuts"; GroupDescription: "Shortcuts:"
Name: "compiler"; Description: "Download the app compiler now (about 706 MB)"; Flags: unchecked

[Files]
Source: "..\..\build_app\dist\LakeShark.exe"; DestDir: "{app}"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{group}\LakeShark.lnk"
Type: files; Name: "{autodesktop}\{#AppTitle}.lnk"

[Icons]
Name: "{group}\LakeShark Studio"; Filename: "{app}\LakeShark.exe"; Parameters: "--studio"; Comment: "Write apps for LakeShark boards"
Name: "{group}\LakeShark Desktop"; Filename: "{app}\LakeShark.exe"; Comment: "Every LakeShark app in windows, run by the board"
Name: "{autodesktop}\{#AppTitle} Studio"; Filename: "{app}\LakeShark.exe"; Parameters: "--studio"; Tasks: desktopicon
Name: "{autodesktop}\{#AppTitle} Desktop"; Filename: "{app}\LakeShark.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\LakeShark.exe"; Parameters: "--get-compiler"; Description: "Downloading the app compiler"; StatusMsg: "Downloading and verifying the app compiler (about 706 MB)..."; Tasks: compiler; Flags: runhidden waituntilterminated
Filename: "{app}\LakeShark.exe"; Parameters: "--studio"; Description: "Open LakeShark Studio"; Flags: postinstall nowait skipifsilent
Filename: "{app}\LakeShark.exe"; Parameters: "--studio"; Flags: nowait skipifnotsilent; Check: RelaunchStudio
Filename: "{app}\LakeShark.exe"; Flags: nowait skipifnotsilent; Check: RelaunchDesktop

[Code]
// An update is started by the old program, and its one-file loader's variables
// would send the new one to the old one's temporary folder: "Failed to load
// Python DLL" instead of a window. This makes the loader start afresh.
function SetEnvironmentVariable(Name, Value: string): Boolean;
external 'SetEnvironmentVariableW@kernel32.dll stdcall';

function InitializeSetup: Boolean;
begin
  SetEnvironmentVariable('PYINSTALLER_RESET_ENVIRONMENT', '1');
  Result := True;
end;

function RelaunchStudio: Boolean;
begin
  Result := ExpandConstant('{param:RELAUNCH|}') = 'studio';
end;

function RelaunchDesktop: Boolean;
begin
  Result := ExpandConstant('{param:RELAUNCH|}') = 'desktop';
end;
