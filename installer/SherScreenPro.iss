#ifndef SourceDir
  #error SourceDir must point to the verified Release payload directory
#endif
#ifndef PackageOut
  #define PackageOut "..\dist"
#endif
#ifndef ReleaseVersion
  #define ReleaseVersion "1.0.6"
#endif

[Setup]
AppId={{EF31FC7F-A3EC-408F-A6B8-0D08CB200EF8}
AppName=SherScreenPro
AppVersion={#ReleaseVersion}
AppPublisher=SherScreenPro
DefaultDirName={localappdata}\Programs\SherScreenPro
DefaultGroupName=SherScreenPro
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
MinVersion=10.0.19045
UsePreviousAppDir=yes
DisableProgramGroupPage=yes
WizardStyle=modern
OutputDir={#PackageOut}
OutputBaseFilename=SherScreenPro-setup-win-x64
Compression=lzma2
SolidCompression=yes
UninstallDisplayIcon={app}\SherScreenPro.exe
SetupLogging=no
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "japanese"; MessagesFile: "compiler:Languages\Japanese.isl"

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\SherScreenPro"; Filename: "{app}\SherScreenPro.exe"; WorkingDir: "{app}"
