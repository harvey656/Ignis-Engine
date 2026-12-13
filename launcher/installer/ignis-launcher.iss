; Inno Setup script for the Ignis launcher (per-user install, no administrator rights needed).
; Built by .github/workflows/launcher-release.yml:  iscc /DAppVersion=0.0.1 /DSourceExe=<path to ignis-launcher.exe> /DOutDir=<dir> ignis-launcher.iss
#ifndef AppVersion
  #define AppVersion "0.0.1"
#endif
#ifndef SourceExe
  #define SourceExe "..\target\release\ignis-launcher.exe"
#endif
#ifndef OutDir
  #define OutDir "."
#endif
[Setup]
AppId={{6D3B7E42-4F2A-4C77-9E41-1A9F5B0C2D11}
AppName=Ignis Launcher
AppVersion={#AppVersion}
AppPublisher=Ignis
DefaultDirName={userpf}\Ignis Launcher
DefaultGroupName=Ignis
; always ask where to install (the default would hide the page when upgrading); the previous folder is pre-filled
DisableDirPage=no
UsePreviousAppDir=yes
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir={#OutDir}
OutputBaseFilename=ignis-launcher-{#AppVersion}-windows-x64-setup
Compression=lzma2
SolidCompression=yes
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
; the launcher's own updater runs this installer silently: close the running launcher, replace it, start it again
CloseApplications=yes
RestartApplications=no
UninstallDisplayIcon={app}\ignis-launcher.exe
[Files]
Source: "{#SourceExe}"; DestDir: "{app}"; Flags: ignoreversion
[Icons]
Name: "{group}\Ignis Launcher"; Filename: "{app}\ignis-launcher.exe"
Name: "{userdesktop}\Ignis Launcher"; Filename: "{app}\ignis-launcher.exe"; Tasks: desktopicon
[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked
[Run]
Filename: "{app}\ignis-launcher.exe"; Description: "Start the launcher"; Flags: nowait postinstall skipifsilent
Filename: "{app}\ignis-launcher.exe"; Flags: nowait; Check: WizardSilent
