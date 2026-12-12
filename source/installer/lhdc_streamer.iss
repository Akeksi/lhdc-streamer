; Inno Setup script for LHDC Streamer
#define MyAppName      "LHDC Streamer"
#define MyAppVersion   "0.9.4"
#define MyAppPublisher "LHDC Streamer"
#define MyAppURL       "https://github.com/Akeksi/lhdc-streamer"
#define MyAppExeName   "lhdc_streamer.exe"
#ifndef MyAppBinary
#define MyAppBinary    "..\..\lhdc_streamer.exe"
#endif

[Setup]
AppId={{8F6D3C4E-2B51-4C93-9E71-1A4E5D2B7A09}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
DefaultDirName={localappdata}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir=..\..\dist
OutputBaseFilename=LHDC-Streamer-v{#MyAppVersion}-Setup
SetupIconFile=..\assets\lhdc_app.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a &Desktop shortcut"; GroupDescription: "Additional shortcuts:"
Name: "autostart";   Description: "Start {#MyAppName} automatically with Windows"; GroupDescription: "Startup:"; Flags: unchecked

[Files]
Source: "{#MyAppBinary}"; DestDir: "{app}"; DestName: "{#MyAppExeName}"; Flags: ignoreversion
Source: "..\..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Start.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Start in background.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Stop.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Pair and start.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Buds status.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Noise cancelling.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Transparency.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\Noise control off.bat"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\distribution\GETTING-STARTED.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\distribution\THIRD-PARTY-NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\third_party\btstack\LICENSE"; DestDir: "{app}\licenses"; DestName: "BTstack.txt"; Flags: ignoreversion
Source: "..\third_party\lhdcv5-encoder\LICENSE"; DestDir: "{app}\licenses"; DestName: "LHDC-Encoder-Apache-2.0.txt"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Parameters: "--tray"; WorkingDir: "{app}"; IconFilename: "{app}\{#MyAppExeName}"
Name: "{autoprograms}\{#MyAppName} (Console)"; Filename: "{app}\Start.bat"; WorkingDir: "{app}"; IconFilename: "{app}\{#MyAppExeName}"
Name: "{autoprograms}\Uninstall {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Parameters: "--tray"; WorkingDir: "{app}"; IconFilename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "{#MyAppName}"; ValueData: """{app}\{#MyAppExeName}"" --tray"; Flags: uninsdeletevalue; Tasks: autostart
; Remove legacy autostart entry name if present
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueName: "LHDC buds"; Flags: deletevalue uninsdeletevalue

[Run]
Filename: "{app}\{#MyAppExeName}"; Parameters: "--tray"; WorkingDir: "{app}"; Description: "Launch {#MyAppName}"; Flags: nowait postinstall skipifsilent unchecked

[Code]
var
  DesktopBox, StartupBox, LaunchBox: TNewCheckBox;

function TaskBox(Caption: String; Offset: Integer): TNewCheckBox;
begin
  Result := TNewCheckBox.Create(WizardForm);
  Result.Parent := WizardForm.SelectTasksPage;
  Result.Caption := Caption;
  Result.SetBounds(WizardForm.TasksList.Left + ScaleX(10),
    WizardForm.TasksList.Top + ScaleY(Offset),
    WizardForm.TasksList.Width - ScaleX(20), ScaleY(26));
end;

procedure LaunchChanged(Sender: TObject);
begin
  WizardForm.RunList.Checked[0] := LaunchBox.Checked;
end;

procedure InitializeWizard;
begin
  { Native controls avoid clipped checklist glyphs at high DPI. Keep Inno's
    task model for /TASKS, remembered choices and unattended installs. }
  DesktopBox := TaskBox('Create a &Desktop shortcut', 8);
  StartupBox := TaskBox('Start {#MyAppName} automatically with &Windows', 44);
  WizardForm.TasksList.Visible := False;
  LaunchBox := TNewCheckBox.Create(WizardForm);
  LaunchBox.Parent := WizardForm.FinishedPage;
  LaunchBox.Caption := 'Launch {#MyAppName}';
  LaunchBox.Visible := False;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpSelectTasks then begin
    DesktopBox.Checked := WizardIsTaskSelected('desktopicon');
    StartupBox.Checked := WizardIsTaskSelected('autostart');
  end else if (CurPageID = wpFinished) and WizardForm.RunList.Visible then begin
    { Keep Inno's postinstall execution and original-user handling. }
    LaunchBox.SetBounds(WizardForm.RunList.Left + ScaleX(10), WizardForm.RunList.Top,
      WizardForm.RunList.Width - ScaleX(20), ScaleY(26));
    LaunchBox.Checked := WizardForm.RunList.Checked[0];
    LaunchBox.OnClick := @LaunchChanged;
    WizardForm.RunList.Visible := False;
    LaunchBox.Visible := True;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Choices: String;
begin
  Result := True;
  if (CurPageID = wpSelectTasks) and not WizardSilent then begin
    if DesktopBox.Checked then Choices := 'desktopicon' else Choices := '!desktopicon';
    if StartupBox.Checked then Choices := Choices + ',autostart' else Choices := Choices + ',!autostart';
    WizardSelectTasks(Choices);

  end;
end;
