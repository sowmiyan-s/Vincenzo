#define MyAppName "Vincenzo"
#ifndef MyAppVersion
  #define MyAppVersion "2.0.0"
#endif
#define MyAppExeName "Vincenzo.exe"
#define MyAppPublisher "Vincenzo"
#define MyAppURL "https://vincenzo-tool.vercel.app"

[Setup]
AppId={{8E7B4F3A-2C1D-4B9E-A5D6-9F1C3E2A4B5C}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL=https://github.com/sowmiyan-s/Vincenzo
AppUpdatesURL=https://github.com/sowmiyan-s/Vincenzo/releases
VersionInfoVersion={#MyAppVersion}
VersionInfoProductName={#MyAppName}
VersionInfoProductVersion={#MyAppVersion}
DefaultDirName={localappdata}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
OutputDir=.
OutputBaseFilename=Vincenzo-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
AppMutex=VincenzoControlPanelMutex
CloseApplications=yes
RestartApplications=no
UninstallDisplayIcon={app}\{#MyAppExeName}
SetupIconFile=assets\vincenzo.ico
WizardImageFile=assets\wizard_large.bmp
WizardSmallImageFile=assets\wizard_small.bmp

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "startup"; Description: "Launch Vincenzo Control Panel when Windows starts"; GroupDescription: "Startup:"; Flags: unchecked

[Files]
Source: "portable\Vincenzo.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\quicksearch.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\qshelper.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\AffHook.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\AffManaged.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "portable\libcef.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\chrome_elf.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\v8_context_snapshot.bin"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\icudtl.dat"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\chrome_100_percent.pak"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\chrome_200_percent.pak"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\resources.pak"; DestDir: "{app}"; Flags: ignoreversion
Source: "portable\supabase_config.json"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "portable\locales\*"; DestDir: "{app}\locales"; Flags: ignoreversion recursesubdirs createallsubdirs

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "{#MyAppName}"; ValueData: """{app}\{#MyAppExeName}"""; Flags: uninsdeletevalue; Tasks: startup

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
Type: files; Name: "{app}\*.log"
Type: filesandordirs; Name: "{app}\cache"
Type: filesandordirs; Name: "{app}\GPUCache"
Type: filesandordirs; Name: "{app}\Code Cache"

[Code]
procedure CloseRunningVincenzo();
var
  ResultCode: Integer;
begin
  Exec('taskkill.exe', '/F /IM Vincenzo.exe /IM quicksearch.exe /IM qshelper.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Sleep(250);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  CloseRunningVincenzo();
  Result := '';
end;

function InitializeUninstall(): Boolean;
begin
  CloseRunningVincenzo();
  Result := True;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
  begin
    RegDeleteValue(HKEY_CURRENT_USER, 'Software\Microsoft\Windows\CurrentVersion\Run', '{#MyAppName}');
  end;
end;
