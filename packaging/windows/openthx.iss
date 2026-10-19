; Per-user installer for openTHX (Inno Setup 6). Built by make_zip.ps1 after
; the zip, from the same staged tree dist\openTHX, into dist\openTHX-setup.exe.
;
;   "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" packaging\windows\openthx.iss
;
; No admin: installs to %LOCALAPPDATA%\Programs\openTHX (the engine writes
; profiles\ next to itself, so the folder must stay user-writable).

#define AppName "openTHX"
#define AppVersion "0.3"
#define Stage "..\..\dist\openTHX"

[Setup]
AppId={{7C2E3C8E-4B6D-4D9A-9B1F-0A5E1C3F2D71}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=openTHX
DefaultDirName={localappdata}\Programs\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=..\..\dist
OutputBaseFilename=openTHX-setup
SetupIconFile=..\..\app\windows\runner\resources\app_icon.ico
UninstallDisplayIcon={app}\openthx.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
CloseApplications=yes

[Tasks]
Name: "startup"; Description: "Start openTHX with Windows (the engine, in the background)"; Flags: unchecked

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Excludes: "profiles\*"; Flags: recursesubdirs ignoreversion
; Profiles: installed only when absent, so an update keeps the user's settings.
Source: "{#Stage}\profiles\*"; DestDir: "{app}\profiles"; Flags: recursesubdirs onlyifdoesntexist uninsneveruninstall

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\openthx.exe"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{userstartup}\{#AppName}"; Filename: "{app}\engine\openthx-engine.exe"; Parameters: "--profiles ""{app}\profiles"""; WorkingDir: "{app}"; Tasks: startup

[Run]
; Always: open the app on the settings tab and run the setup check
; (VB-Cable, the 7.1 cable format, the THX DLL).
Filename: "{app}\openthx.exe"; Parameters: "--check-setup"; Flags: postinstall nowait skipifsilent

[UninstallRun]
; The engine has no --quit flag: stop this install's app and engine before the
; files go (only processes running from {app}; a portable copy elsewhere stays).
; System32's PowerShell by full path; the folder is quoted for PowerShell
; (an apostrophe in it doubled) and compared as text, not as a wildcard.
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""Get-Process openthx, openthx-engine -ErrorAction SilentlyContinue | Where-Object {{ $_.Path -and $_.Path.StartsWith('{code:AppForPowerShell}\', 'OrdinalIgnoreCase') } | Stop-Process -Force"""; Flags: runhidden; RunOnceId: "KillOpenThx"

[Code]
// {app} inside a single-quoted PowerShell string: ' becomes ''.
function AppForPowerShell(Param: String): String;
begin
  Result := ExpandConstant('{app}');
  StringChangeEx(Result, '''', '''''', True);
end;

// Uninstall keeps profiles\ (settings, EQ, calibration) unless the user says
// otherwise. Silent uninstalls keep them.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
  begin
    if not UninstallSilent and
       (MsgBox('Remove the openTHX settings too (profiles folder)?' + #13#10 +
               ExpandConstant('{app}\profiles'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES) then
      DelTree(ExpandConstant('{app}\profiles'), True, True, True);
    // The folder itself goes once it is empty.
    RemoveDir(ExpandConstant('{app}'));
  end;
end;
