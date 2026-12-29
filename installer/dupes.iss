; Per-user installer. Built by the "installer" CMake target, which passes
; AppVersion and StageDir.

[Setup]
; Never change AppId: it is how a new version finds the one it replaces.
AppId={{7CFA6C66-21CD-409C-8883-41654B7C8963}
AppName=Dupes
AppVersion={#AppVersion}
AppVerName=Dupes {#AppVersion}
UninstallDisplayName=Dupes
UninstallDisplayIcon={app}\Dupes.exe

; For the current user only, so no administrator prompt. {autopf} is then
; %LOCALAPPDATA%\Programs.
PrivilegesRequired=lowest
DefaultDirName={autopf}\Dupes
DisableProgramGroupPage=yes

; Qt 6.11 needs 64-bit Windows 10 1809 or later.
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763

OutputBaseFilename=dupes-{#AppVersion}-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern dynamic

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Icons]
Name: "{autoprograms}\Dupes"; Filename: "{app}\Dupes.exe"

[Run]
Filename: "{app}\Dupes.exe"; Description: "{cm:LaunchProgram,Dupes}"; Flags: nowait postinstall skipifsilent
