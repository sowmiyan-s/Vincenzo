#define MyAppName "Vincenzo"
#define MyAppVersion "1.0.0"
#define MyAppExeName "Vincenzo.exe"

[Setup]
AppId={{8E7B4F3A-2C1D-4B9E-A5D6-9F1C3E2A4B5C}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
DefaultDirName={localappdata}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
OutputDir=.
OutputBaseFilename=Vincenzo-Setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
SetupIconFile=assets\vincenzo.ico
WizardImageFile=assets\wizard_large.bmp
WizardSmallImageFile=assets\wizard_small.bmp

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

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

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
