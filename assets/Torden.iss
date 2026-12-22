#define Version GetStringFileInfo(Stage + "\Torden.exe", "ProductVersion")
#define AppKey "Software\Microsoft\Windows\CurrentVersion\App Paths\Torden.exe"
#define FolderKey "Software\Classes\Directory\shell\dev.torden.terminal"
#define BackgroundKey "Software\Classes\Directory\Background\shell\dev.torden.terminal"

[Setup]
AppId=dev.torden.terminal
AppName=Torden
AppVersion={#Version}
AppPublisher=FiercestT
AppPublisherURL=https://github.com/FiercestT/Torden
VersionInfoVersion={#Version}
SetupArchitecture=x64
PrivilegesRequired=lowest
DefaultDirName={localappdata}\Programs\Torden
DisableDirPage=yes
DisableProgramGroupPage=yes
CloseApplications=no
ChangesAssociations=yes
SetupIconFile=Torden.ico
UninstallDisplayIcon={app}\Torden.exe
OutputBaseFilename=Torden-Setup
SolidCompression=yes

[InstallDelete]
Type: files; Name: "{app}\SDL3.dll"; Check: IsTordenUpgrade
Type: files; Name: "{app}\licenses\SDL.txt"; Check: IsTordenUpgrade

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{userprograms}\Torden"; Filename: "{app}\Torden.exe"; WorkingDir: "{%USERPROFILE}"

[Registry]
Root: HKCU; Subkey: "{#AppKey}"; ValueType: string; ValueData: "{app}\Torden.exe"; Flags: uninsdeletevalue uninsdeletekeyifempty
; Icon is a file path. Only the command needs quotes; the final dot keeps
; a root's backslash from escaping the closing quote.
Root: HKCU; Subkey: "{#FolderKey}"; ValueType: string; ValueData: "Open in Torden"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "{#FolderKey}"; ValueName: "Icon"; ValueType: string; ValueData: "{app}\Torden.exe"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "{#FolderKey}\command"; ValueType: string; ValueData: """{app}\Torden.exe"" --working-directory ""%1\."""; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "{#BackgroundKey}"; ValueType: string; ValueData: "Open in Torden"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "{#BackgroundKey}"; ValueName: "Icon"; ValueType: string; ValueData: "{app}\Torden.exe"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "{#BackgroundKey}\command"; ValueType: string; ValueData: """{app}\Torden.exe"" --working-directory ""%V\."""; Flags: uninsdeletevalue uninsdeletekeyifempty

[Run]
Filename: "{app}\Torden.exe"; Description: "Launch Torden"; Flags: postinstall nowait skipifsilent

[Code]
function IsTordenUpgrade(): Boolean;
var
  Existing: String;
begin
  Result := RegQueryStringValue(HKCU, '{#AppKey}', '', Existing) and
    (CompareText(Existing, ExpandConstant('{app}\Torden.exe')) = 0) and FileExists(Existing);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Existing: String;
begin
  if FileExists(ExpandConstant('{app}\.torden-install')) then
    Result := 'Remove your source installation with python tools/build.py --uninstall first. Your settings will be kept.'
  else if RegQueryStringValue(HKCU, '{#AppKey}', '', Existing) then begin
    if CompareText(Existing, ExpandConstant('{app}\Torden.exe')) <> 0 then
      Result := 'Another application is registered as Torden.exe: ' + Existing;
  end else if FileExists(ExpandConstant('{app}\Torden.exe')) or FileExists(ExpandConstant('{userprograms}\Torden.lnk')) then
    Result := 'An existing Torden executable or Start menu shortcut would be overwritten.';
end;
