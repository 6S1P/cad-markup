; Inno Setup script for the CAD Markup desktop app. Built by app/deploy.sh.
#define AppVersion "0.2.0"
; deploy.sh passes /DDist=<folder> when DIST is set.
#ifndef Dist
  #define Dist "dist"
#endif

[Setup]
AppId={{5C7A2F6E-3B1D-4E52-9C1A-CADA0D0E0F02}
AppName=CAD Markup
AppVersion={#AppVersion}
AppPublisher=CAD Markup
DefaultDirName={autopf}\CAD Markup
DefaultGroupName=CAD Markup
UninstallDisplayIcon={app}\CADMarkup.exe
SetupIconFile=icon.ico
OutputDir={#Dist}
OutputBaseFilename=CADMarkup-Setup
Compression=lzma2
SolidCompression=yes
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequiredOverridesAllowed=dialog
ChangesAssociations=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "Create a desktop icon"; GroupDescription: "Shortcuts:"

[Files]
Source: "{#Dist}\CAD Markup\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Icons]
Name: "{group}\CAD Markup"; Filename: "{app}\CADMarkup.exe"
Name: "{autodesktop}\CAD Markup"; Filename: "{app}\CADMarkup.exe"; Tasks: desktopicon

[Registry]
; Windows picks the program by the LAST extension, so ".cad.json" files count as ".json".
; We register CAD Markup as an "Open with" choice for .json files (it opens .cad.json models)
; rather than taking over every .json file.
Root: HKA; Subkey: "Software\Classes\CADMarkup.Model"; ValueType: string; ValueData: "CAD Markup model"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\CADMarkup.Model\DefaultIcon"; ValueType: string; ValueData: "{app}\CADMarkup.exe,0"
Root: HKA; Subkey: "Software\Classes\CADMarkup.Model\shell\open\command"; ValueType: string; ValueData: """{app}\CADMarkup.exe"" ""%1"""
Root: HKA; Subkey: "Software\Classes\.json\OpenWithProgids"; ValueType: string; ValueName: "CADMarkup.Model"; ValueData: ""; Flags: uninsdeletevalue
Root: HKA; Subkey: "Software\Classes\Applications\CADMarkup.exe\SupportedTypes"; ValueType: string; ValueName: ".json"; ValueData: ""

[Run]
Filename: "{app}\CADMarkup.exe"; Description: "Start CAD Markup"; Flags: nowait postinstall skipifsilent
