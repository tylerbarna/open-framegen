#ifndef MyAppVersion
  #define MyAppVersion "0.2.0"
#endif
#ifndef StageDir
  #define StageDir "..\dist\stage"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif

[Setup]
AppId={{8D6B4F43-2E68-4A9E-B1F2-5C8C7F9C1021}
AppName=OpenFrameGen
AppVersion={#MyAppVersion}
AppVerName=OpenFrameGen v{#MyAppVersion}
AppPublisher=OpenFrameGen Contributors
AppPublisherURL=https://github.com/tylerbarna/open-framegen
AppSupportURL=https://github.com/tylerbarna/open-framegen/issues
DefaultDirName={localappdata}\Programs\OpenFrameGen
DefaultGroupName=OpenFrameGen
DisableProgramGroupPage=yes
LicenseFile=..\LICENSE
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir={#OutputDir}
OutputBaseFilename=OpenFrameGen-v{#MyAppVersion}-win64-Setup
SetupIconFile=..\resources\open_framegen.ico
UninstallDisplayIcon={app}\OpenFrameGen.exe
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
ChangesEnvironment=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "addtopath"; Description: "Add open-framegen CLI to user PATH"; GroupDescription: "CLI Integration:"

[Files]
Source: "{#StageDir}\OpenFrameGen.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\open-framegen.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\ofg-bench.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\CHANGELOG.md"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#StageDir}\shaders\*"; DestDir: "{app}\shaders"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\OpenFrameGen"; Filename: "{app}\OpenFrameGen.exe"
Name: "{autodesktop}\OpenFrameGen"; Filename: "{app}\OpenFrameGen.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Environment"; ValueType: expandsz; ValueName: "Path"; ValueData: "{olddata};{app}"; Tasks: addtopath; Check: NeedsAddPath(ExpandConstant('{app}'))

[Run]
Filename: "{app}\OpenFrameGen.exe"; Description: "{cm:LaunchProgram,OpenFrameGen}"; Flags: nowait postinstall skipifsilent

[Code]
function NeedsAddPath(Param: string): Boolean;
var
  OrigPath: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
  begin
    Result := True;
    exit;
  end;
  Result := Pos(';' + Uppercase(Param) + ';', ';' + Uppercase(OrigPath) + ';') = 0;
end;
