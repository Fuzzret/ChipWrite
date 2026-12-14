; Inno Setup script. Build: iscc /DVersion=0.5.0 /DSource=<folder of the x64 package> installer\chipwrite.iss
; Installs for the current user, so it needs no administrator rights.
[Setup]
AppId={{7C1A52F4-3B8E-4E0B-9C57-8F1D0C6B2A91}
AppName=ChipWrite
AppVersion={#Version}
AppPublisher=Fuzzret
AppPublisherURL=https://github.com/Fuzzret/ChipWrite
AppMutex=ChipWrite.running
DefaultDirName={autopf}\ChipWrite
DefaultGroupName=ChipWrite
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
ChangesAssociations=yes
LicenseFile={#Source}\LICENSE
OutputBaseFilename=ChipWrite-{#Version}-setup-x64
OutputDir=..\dist
Compression=lzma2
SolidCompression=yes
UninstallDisplayIcon={app}\chipwrite.exe
SetupIconFile=..\assets\chipwrite.ico

[Tasks]
Name: "openwith"; Description: "Add ChipWrite to ""Open with"" for MIDI files"
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\ChipWrite"; Filename: "{app}\chipwrite.exe"
Name: "{autodesktop}\ChipWrite"; Filename: "{app}\chipwrite.exe"; Tasks: desktopicon

; The same keys the program writes from Settings > System.
[Registry]
Root: HKCU; Subkey: "Software\Classes\ChipWrite.midi"; ValueType: string; ValueData: "MIDI song"; Flags: uninsdeletekey; Tasks: openwith
Root: HKCU; Subkey: "Software\Classes\ChipWrite.midi\shell\open\command"; ValueType: string; ValueData: """{app}\chipwrite.exe"" ""%1"""; Tasks: openwith
Root: HKCU; Subkey: "Software\Classes\.mid\OpenWithProgids"; ValueType: string; ValueName: "ChipWrite.midi"; ValueData: ""; Flags: uninsdeletevalue; Tasks: openwith
Root: HKCU; Subkey: "Software\Classes\.midi\OpenWithProgids"; ValueType: string; ValueName: "ChipWrite.midi"; ValueData: ""; Flags: uninsdeletevalue; Tasks: openwith
Root: HKCU; Subkey: "Software\Classes\.rmi\OpenWithProgids"; ValueType: string; ValueName: "ChipWrite.midi"; ValueData: ""; Flags: uninsdeletevalue; Tasks: openwith
Root: HKCU; Subkey: "Software\Classes\.smf\OpenWithProgids"; ValueType: string; ValueName: "ChipWrite.midi"; ValueData: ""; Flags: uninsdeletevalue; Tasks: openwith
Root: HKCU; Subkey: "Software\ChipWrite"; Flags: uninsdeletekey; Tasks: openwith
Root: HKCU; Subkey: "Software\ChipWrite\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "ChipWrite"; Tasks: openwith
Root: HKCU; Subkey: "Software\ChipWrite\Capabilities\FileAssociations"; ValueType: string; ValueName: ".mid"; ValueData: "ChipWrite.midi"; Tasks: openwith
Root: HKCU; Subkey: "Software\ChipWrite\Capabilities\FileAssociations"; ValueType: string; ValueName: ".midi"; ValueData: "ChipWrite.midi"; Tasks: openwith
Root: HKCU; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "ChipWrite"; ValueData: "Software\ChipWrite\Capabilities"; Flags: uninsdeletevalue; Tasks: openwith

[Run]
Filename: "{app}\chipwrite.exe"; Description: "Start ChipWrite"; Flags: nowait postinstall skipifsilent
