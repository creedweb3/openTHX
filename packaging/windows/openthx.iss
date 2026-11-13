; Per-user installer for openTHX (Inno Setup 6). Built by make_zip.ps1 after
; the zip, from the same staged tree dist\openTHX, into dist\openTHX-setup.exe.
;
;   "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" packaging\windows\openthx.iss
;
; No admin: installs to %LOCALAPPDATA%\Programs\openTHX (the engine writes
; profiles\ next to itself, so the folder must stay user-writable).

#define AppName "openTHX"
#define AppVersion "0.5.1"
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
Name: "vbcable"; Description: "Install VB-Cable if missing (required: downloaded from vb-audio.com, asks for admin once)"
Name: "startup"; Description: "Start openTHX with Windows (the engine, in the background)"; Flags: unchecked

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Excludes: "profiles\*"; Flags: recursesubdirs ignoreversion
; Profiles: installed only when absent, so an update keeps the user's settings.
Source: "{#Stage}\profiles\*"; DestDir: "{app}\profiles"; Flags: recursesubdirs onlyifdoesntexist uninsneveruninstall

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\openthx.exe"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"

[InstallDelete]
; Up to 0.5 the logon entry was this shortcut to the engine itself, which
; opened a console window at every login. Now it is the Run value below.
Type: files; Name: "{userstartup}\{#AppName}.lnk"

[Registry]
; The same Run value the app's "start with windows" switch writes, so the
; switch shows it. The launcher starts the engine with no console window.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "openTHX"; ValueData: """{app}\engine\openthx-background.exe"" --profiles ""{app}\profiles"""; Flags: uninsdeletevalue; Tasks: startup

[Run]
; Setup itself runs during the install (CurStepChanged below). Then the app
; opens on the settings tab and fixes what only it can (the default output).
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

var
  Restart: Boolean;

// The setup check (packaging\windows\check_setup.ps1), its JSON line as text.
function RunCheck(Params: String): String;
var
  Res: Integer;
  Captured: TExecOutput;
  I: Integer;
begin
  Result := '';
  if ExecAndCaptureOutput(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
       '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\packaging\windows\check_setup.ps1') + '" ' + Params,
       ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, Res, Captured) then
    for I := 0 to GetArrayLength(Captured.StdOut) - 1 do
      Result := Result + Captured.StdOut[I];
end;

// After the files are in place: set everything up, so the first start of the
// app finds a working install. VB-Cable (if picked): VB-Audio's signed
// installer, one admin prompt. Then the cable at 7.1 named "openTHX", the THX
// DLL, the profiles and the headphones. VB-Audio asks for a restart after
// installing the cable; when it was installed here, the finish page offers
// one, and the app opens once at the next login to finish what needed it.
procedure CurStepChanged(CurStep: TSetupStep);
var
  Before, After: String;
begin
  if (CurStep <> ssPostInstall) or WizardSilent then Exit;
  WizardForm.StatusLabel.Caption := 'Setting up VB-Cable and THX...';
  Before := RunCheck('');
  if WizardIsTaskSelected('vbcable') then
    After := RunCheck('-Fix')
  else
    After := RunCheck('-Fix -Only cable71,dll,profiles,output');
  Restart := WizardIsTaskSelected('vbcable') and (Pos('"id":"cable","name":"vb-cable","ok":false', Before) > 0)
             and (Pos('"id":"cable","name":"vb-cable","ok":true', After) > 0)
             or (Pos('"reboot"', After) > 0);
  if Restart then
    RegWriteStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\RunOnce', 'openTHX setup',
                        '"' + ExpandConstant('{app}\openthx.exe') + '" --check-setup');
end;

function NeedRestart(): Boolean;
begin
  Result := Restart;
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
