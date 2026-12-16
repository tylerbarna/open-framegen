#ifndef MyAppVersion
  #define MyAppVersion "0.2.3"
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
AppMutex=Local\OpenFrameGenGuiMutex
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
Source: "{#StageDir}\profiles\*"; DestDir: "{app}\profiles"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "{#StageDir}\docs\*"; DestDir: "{app}\docs"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

[Icons]
Name: "{autoprograms}\OpenFrameGen"; Filename: "{app}\OpenFrameGen.exe"
Name: "{autodesktop}\OpenFrameGen"; Filename: "{app}\OpenFrameGen.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Environment"; ValueType: expandsz; ValueName: "Path"; ValueData: "{code:GetPathWithApp}"; Tasks: addtopath; Check: NeedsAddPath(ExpandConstant('{app}'))

[Run]
Filename: "{app}\OpenFrameGen.exe"; Description: "{cm:LaunchProgram,OpenFrameGen}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[Code]
function NormalizePathEntry(const S: string): string;
begin
  Result := Trim(S);
  while (Length(Result) > 0) and (Result[Length(Result)] = '\') do
  begin
    if (Length(Result) = 3) and (Result[2] = ':') then
      break;
    Result := Copy(Result, 1, Length(Result) - 1);
  end;
end;

function PathContainsEntry(const PathList, Target: string): Boolean;
var
  Rest, Segment, NormTarget: string;
  SepPos: Integer;
begin
  Result := False;
  NormTarget := Uppercase(NormalizePathEntry(Target));
  if NormTarget = '' then
    exit;

  Rest := PathList;
  while Rest <> '' do
  begin
    SepPos := Pos(';', Rest);
    if SepPos > 0 then
    begin
      Segment := Copy(Rest, 1, SepPos - 1);
      Rest := Copy(Rest, SepPos + 1, Length(Rest) - SepPos);
    end
    else
    begin
      Segment := Rest;
      Rest := '';
    end;

    Segment := NormalizePathEntry(Segment);
    if (Segment <> '') and (Uppercase(Segment) = NormTarget) then
    begin
      Result := True;
      exit;
    end;
  end;
end;

function FilterPathEntry(const PathList, Target: string; var Removed: Boolean): string;
var
  Rest, Segment, NormTarget, CleanSeg: string;
  SepPos: Integer;
begin
  Result := '';
  Removed := False;
  NormTarget := Uppercase(NormalizePathEntry(Target));

  Rest := PathList;
  while Rest <> '' do
  begin
    SepPos := Pos(';', Rest);
    if SepPos > 0 then
    begin
      Segment := Copy(Rest, 1, SepPos - 1);
      Rest := Copy(Rest, SepPos + 1, Length(Rest) - SepPos);
    end
    else
    begin
      Segment := Rest;
      Rest := '';
    end;

    CleanSeg := Trim(Segment);
    if CleanSeg <> '' then
    begin
      if (NormTarget <> '') and (Uppercase(NormalizePathEntry(CleanSeg)) = NormTarget) then
      begin
        Removed := True;
      end
      else
      begin
        if Result <> '' then
          Result := Result + ';' + CleanSeg
        else
          Result := CleanSeg;
      end;
    end;
  end;
end;

function NeedsAddPath(Param: string): Boolean;
var
  OrigPath: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
  begin
    Result := True;
    exit;
  end;
  Result := not PathContainsEntry(OrigPath, Param);
end;

function GetPathWithApp(Param: string): string;
var
  OrigPath, Target, Filtered: string;
  Removed: Boolean;
begin
  Target := NormalizePathEntry(ExpandConstant('{app}'));
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
  begin
    Result := Target;
    exit;
  end;

  Filtered := FilterPathEntry(OrigPath, Target, Removed);
  if Filtered <> '' then
    Result := Filtered + ';' + Target
  else
    Result := Target;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  OrigPath, NewPath, Target: string;
  Removed: Boolean;
begin
  { Run during usUninstall so ChangesEnvironment=yes broadcasts WM_SETTINGCHANGE afterward }
  if CurUninstallStep <> usUninstall then
    exit;

  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
    exit;

  Target := ExpandConstant('{app}');
  NewPath := FilterPathEntry(OrigPath, Target, Removed);
  if not Removed then
    exit;

  if NewPath <> '' then
    RegWriteExpandStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', NewPath)
  else
    RegDeleteValue(HKEY_CURRENT_USER, 'Environment', 'Path');
end;
