#define MyAppName "Livestream Leveler"

#ifndef MyAppVersion
#define MyAppVersion "0.0.0"
#endif

#ifndef SourceStandaloneExe
#define SourceStandaloneExe "..\..\..\stage-standalone\Livestream Leveler.exe"
#endif

#ifndef SourceVst3Dir
#define SourceVst3Dir "..\..\..\stage\Livestream Leveler.vst3"
#endif

#ifndef OutputDir
#define OutputDir "..\..\..\installer-output"
#endif

[Setup]
AppId={{F66A1AFF-A52B-4905-B6DB-D4AE5B5AFDAE}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=Michael Curtis
AppPublisherURL=https://producedbymkc.com
AppSupportURL=https://producedbymkc.com
AppUpdatesURL=https://producedbymkc.com
DefaultDirName={autopf}\Livestream Leveler
DefaultGroupName=Livestream Leveler
DisableProgramGroupPage=yes
LicenseFile=..\LICENSE.txt
OutputDir={#OutputDir}
OutputBaseFilename=LivestreamLeveler-{#MyAppVersion}-windows-setup
Compression=lzma
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
UninstallDisplayIcon={app}\Livestream Leveler.exe
; Authenticode: CI defines EnableSigning + a SignCmd sign tool
; (/DEnableSigning "/SSignCmd=signtool sign ... $f") when the cert
; secrets are configured. Signs the setup EXE and the uninstaller.
#ifdef EnableSigning
SignTool=SignCmd
SignedUninstaller=yes
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
FinishedLabel=Setup has finished installing [name] on your computer.%n%nStandalone opens with audio input muted to prevent feedback. Choose Options > Audio/MIDI Settings, then Unmute Input when routing is safe.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
; Current product name, plus the pre-rename beta bundle so upgrades do not
; leave a ghost "Stream Leveler.vst3" beside the new install (mac pkg does
; the same cleanup in its preinstall script).
Type: filesandordirs; Name: "{commoncf}\VST3\Livestream Leveler.vst3"
Type: filesandordirs; Name: "{commoncf}\VST3\Stream Leveler.vst3"

[Files]
Source: "{#SourceStandaloneExe}"; DestDir: "{app}"; DestName: "Livestream Leveler.exe"; Flags: ignoreversion
Source: "{#SourceVst3Dir}\*"; DestDir: "{commoncf}\VST3\Livestream Leveler.vst3"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Livestream Leveler"; Filename: "{app}\Livestream Leveler.exe"
Name: "{autodesktop}\Livestream Leveler"; Filename: "{app}\Livestream Leveler.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Livestream Leveler.exe"; Description: "{cm:LaunchProgram,Livestream Leveler}"; Flags: nowait postinstall skipifsilent
