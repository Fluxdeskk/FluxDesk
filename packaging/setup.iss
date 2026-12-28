; The installer for Windows. packaging/setup.ps1 compiles it with Inno Setup 6.6 or newer.
;
; It installs the files of the portable package for one person, without an
; administrator, into a folder that the app's own updates may change.
; setup.ps1 writes the names, languages, texts and folders used here into Extra.
#include Extra + "\values.iss"

[Setup]
AppId={#MyId}
AppName={#MyName}
AppVersion={#MyVersion}
AppVerName={#MyName}
AppPublisher={#MyPublisher}
#ifdef MyUrl
AppPublisherURL={#MyUrl}
AppSupportURL={#MyUrl}
#endif
VersionInfoVersion={#MyVersion}
VersionInfoProductName={#MyName}
VersionInfoDescription={#MyName} Setup
VersionInfoCompany={#MyPublisher}
OutputDir={#MyOut}
OutputBaseFilename={#MyFile}
#ifdef MyIcon
SetupIconFile={#MyIcon}
#endif
UninstallDisplayIcon={app}\{#MyProgram}.exe
UninstallDisplayName={#MyName}
DefaultDirName={localappdata}\Programs\{#MyName}
PrivilegesRequired=lowest
#if MyArch == "arm64"
ArchitecturesAllowed=arm64
ArchitecturesInstallIn64BitMode=arm64
#else
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#endif
MinVersion=10.0.17763
WizardStyle=modern dynamic
DisableProgramGroupPage=yes
DisableReadyPage=yes
ShowLanguageDialog=auto
Compression=lzma2/max
SolidCompression=yes
SetupMutex={#MyId}.Setup
; Ends programs that still use the files. The app itself is asked first, see PrepareToInstall.
CloseApplications=force
RestartApplications=no

[Languages]
#include Extra + "\languages.iss"

[CustomMessages]
#include Extra + "\texts.iss"

[Tasks]
Name: desktop; Description: "{cm:CreateDesktopIcon}"

[InstallDelete]
; An update that was cut off would put the earlier files back over these.
Type: filesandordirs; Name: "{app}\.fluxdesk-update*"

[Files]
Source: "{#MySource}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{userprograms}\{#MyName}"; Filename: "{app}\{#MyProgram}.exe"
Name: "{userdesktop}\{#MyName}"; Filename: "{app}\{#MyProgram}.exe"; Tasks: desktop

[Run]
; Someone may have started Setup from far away, through the app it replaces. So it comes back by itself.
Filename: "{app}\{#MyProgram}.exe"; Parameters: "--background --replace"; Flags: nowait; Check: Ran
Filename: "{app}\{#MyProgram}.exe"; Parameters: "--replace"; Description: "{cm:LaunchProgram,{#MyName}}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Files that later updates brought. Setup installs only into a folder of its own, see Foreign.
Type: files; Name: "{app}\*.dll"
Type: files; Name: "{app}\.fluxdesk-files"
Type: filesandordirs; Name: "{app}\.fluxdesk-*"
#include Extra + "\folders.iss"

[Code]
const
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  SettingsKey = 'Software\{#MyCompany}\{#MyName}';
var
  WasRunning, DropSettings: Boolean;

function ProgramIn(const Folder: String): String;
begin
  Result := AddBackslash(Folder) + '{#MyProgram}.exe';
end;

function Ran: Boolean;
begin
  Result := WasRunning;
end;

// Windows lets nobody write to a program that runs.
function Busy(const Path: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if not FileExists(Path) then Exit;
  try
    Stream := TFileStream.Create(Path, fmOpenReadWrite or fmShareExclusive);
    Stream.Free;
  except
    Result := True;
  end;
end;

// Asks the app to end, which an app in the tray does for no window message.
function Ended(const Path: String): Boolean;
var
  Code, I: Integer;
begin
  if Busy(Path) then Exec(Path, '--quit', '', SW_HIDE, ewWaitUntilTerminated, Code);
  for I := 1 to 20 do begin
    if not Busy(Path) then Break;
    Sleep(250);
  end;
  Result := not Busy(Path);
end;

// A folder with other people's files in it. Uninstalling would have to pick them apart.
function Foreign(const Folder: String): Boolean;
var
  Found: TFindRec;
begin
  Result := False;
  if FileExists(ProgramIn(Folder)) then Exit;
  if CompareText(RemoveBackslash(Folder), ExpandConstant('{localappdata}\Programs\{#MyName}')) = 0 then Exit;
  if not FindFirst(AddBackslash(Folder) + '*', Found) then Exit;
  try
    repeat
      if (Found.Name <> '.') and (Found.Name <> '..') then Result := True;
    until Result or not FindNext(Found);
  finally
    FindClose(Found);
  end;
end;

function NextButtonClick(Page: Integer): Boolean;
begin
  Result := (Page <> wpSelectDir) or not Foreign(WizardDirValue);
  if not Result then SuppressibleMsgBox(CustomMessage('EmptyFolder'), mbError, MB_OK, IDOK);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Path: String;
begin
  Result := '';
  if Foreign(WizardDirValue) then begin
    Result := CustomMessage('EmptyFolder');
    Exit;
  end;
  Path := ProgramIn(WizardDirValue);
  WasRunning := Busy(Path);
  // Only a copy from Setup is sure to know the switch. Windows ends any other below.
  if WasRunning and RegKeyExists(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#MyId}_is1') then Ended(Path);
end;

// The parts that an administrator approved lie outside the folder and serve every copy on this PC.
procedure DropSystemParts;
var
  Service, Screens, Camera: Boolean;
  Code: Integer;
begin
  Service := RegKeyExists(HKLM64, 'SYSTEM\CurrentControlSet\Services\FluxDeskHost');
  Screens := DirExists(ExpandConstant('{commonpf64}\FluxDesk Virtual Screen'));
  Camera := RegKeyExists(HKLM64, 'SOFTWARE\FluxDesk\Camera');
  if not (Service or Screens or Camera) then Exit;
  if SuppressibleMsgBox(CustomMessage('SystemParts'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) <> IDYES then Exit;
  if Service then ShellExec('runas', ExpandConstant('{app}\FluxService.exe'), 'remove', '', SW_HIDE, ewWaitUntilTerminated, Code);
  if Screens then ShellExec('runas', ExpandConstant('{app}\FluxScreen.exe'), 'remove', '', SW_HIDE, ewWaitUntilTerminated, Code);
  if Camera then ShellExec('runas', ExpandConstant('{app}\FluxScreen.exe'), 'nocamera', '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

// Whether a value in the registry names the program that goes. Another copy keeps its entries.
function Names(const Key, Value: String): Boolean;
var
  Text: String;
begin
  Result := False;
  if not RegQueryStringValue(HKCU, Key, Value, Text) then Exit;
  StringChangeEx(Text, '/', '\', True);
  Result := Pos(Lowercase(ProgramIn(ExpandConstant('{app}'))), Lowercase(Text)) > 0;
end;

// What the app wrote for itself.
procedure DropEntries;
begin
  if Names(RunKey, '{#MyName}') then RegDeleteValue(HKCU, RunKey, '{#MyName}');
  // The app adds that entry once for each folder, so a later installation needs this one gone.
  if Names(SettingsKey, 'openAtSignInFor') then RegDeleteValue(HKCU, SettingsKey, 'openAtSignInFor');
  if Names('Software\Classes\flux\shell\open\command', '') then RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\flux');
end;

function InitializeUninstall: Boolean;
begin
  Result := False;
  while not Ended(ProgramIn(ExpandConstant('{app}'))) do
    if SuppressibleMsgBox(CustomMessage('StillRuns'), mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY then Exit;
  Result := True;
end;

procedure CurUninstallStepChanged(CurStep: TUninstallStep);
begin
  if CurStep = usUninstall then begin
    DropSystemParts;
    DropEntries;
    DropSettings := SuppressibleMsgBox(CustomMessage('Settings'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES;
  end else if (CurStep = usPostUninstall) and DropSettings then begin
    RegDeleteKeyIncludingSubkeys(HKCU, SettingsKey);
    DelTree(ExpandConstant('{localappdata}\{#MyCompany}\{#MyName}'), True, True, True);
  end;
end;
