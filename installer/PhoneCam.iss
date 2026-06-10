; PhoneCam Windows installer (Inno Setup 6).
; Build: ISCC.exe PhoneCam.iss   (after building the Release solution)
; The setup exe is written into this folder, next to the phone APK, so users
; can grab both from one place.
; Installs the app + virtual-camera DLL and registers the DLL (regserver),
; so no manual install-vcam.cmd step is needed.

#define MyAppName "PhoneCam"
#define MyAppVersion "1.0.0"
#define MyAppExeName "PhoneCam.exe"

[Setup]
AppId={{7C9E4A1B-2D5F-4B8A-9C3E-6F1D8B7A2E50}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=PhoneCam contributors
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
; Admin is required to register the virtual-camera COM DLL under HKLM.
PrivilegesRequired=admin
OutputDir=.
OutputBaseFilename=PhoneCam-Setup-{#MyAppVersion}
SetupIconFile=..\windows\PhoneCam\app.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
CloseApplications=yes
MinVersion=10.0.22621

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\windows\bin\Release\PhoneCam.exe"; DestDir: "{app}"; Flags: ignoreversion
; regserver: registers the virtual camera on install, unregisters on uninstall.
Source: "..\windows\bin\Release\PhoneCamSource.dll"; DestDir: "{app}"; Flags: ignoreversion regserver 64bit

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#MyAppName}}"; Flags: nowait postinstall skipifsilent
Filename: "https://vb-audio.com/Cable/"; Description: "Open the VB-Cable download page (needed to use the phone as a microphone)"; Flags: shellexec nowait postinstall skipifsilent unchecked
