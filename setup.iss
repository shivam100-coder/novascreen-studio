[Setup]
AppId=Novacraft.NovaScreenStudio
AppName=NovaScreen Studio
AppVersion=2.1
AppPublisher=Novacraft Technology
AppSupportURL=https://wa.me/916376612567
DefaultDirName={localappdata}\Programs\NovaScreen Studio
PrivilegesRequired=lowest
DisableProgramGroupPage=yes
DisableDirPage=yes
UninstallDisplayIcon={app}\NovaScreen.exe
OutputDir=dist
OutputBaseFilename=NovaScreen-Setup-2.1-{#Arch}
Compression=lzma
SolidCompression=yes
WizardStyle=modern
MinVersion=10.0
CloseApplications=no
RestartApplications=no
#if Arch == "x64"
ArchitecturesAllowed=x64compatible
#endif

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts"

[Files]
Source: "dist\NovaScreen-{#Arch}.exe"; DestDir: "{app}"; DestName: "NovaScreen.exe"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\NovaScreen Studio"; Filename: "{app}\NovaScreen.exe"
Name: "{userdesktop}\NovaScreen Studio"; Filename: "{app}\NovaScreen.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\NovaScreen.exe"; Description: "Launch NovaScreen Studio"; Flags: postinstall nowait skipifsilent
