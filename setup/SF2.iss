; Setup for the SYMBiFACE II addon for Retro Virtual Machine 2.x.
; Build with build-setup.ps1 (or: ISCC.exe SF2.iss).
;
; RVM 2.x has no installer, so setup looks for RetroVirtualMachine.exe itself (see [Code]):
; a running RVM, shortcuts, the folders in RVM's own settings, common folders, then local drives.

#define AppName "SYMBiFACE II for Retro Virtual Machine"
#define AppVer "1.1.0"
#define Mem "lua\rvm\machine\amstradcpc\devices\misc"

[Setup]
AppId={{B355758F-B058-4E5D-965F-A3B4E1B4083B}
AppName={#AppName}
AppVersion={#AppVer}
AppVerName={#AppName} {#AppVer}
UninstallDisplayName={#AppName}
DefaultDirName={code:GetDefaultDir}
AppendDefaultDirName=no
DirExistsWarning=no
DisableProgramGroupPage=yes
DisableWelcomePage=no
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallFilesDir={app}\{#Mem}\symbiface2\uninstall
OutputDir=Output
OutputBaseFilename=SF2-RVM-Setup-{#AppVer}
WizardStyle=modern
Compression=lzma2
SolidCompression=yes

[Messages]
SelectDirLabel3=The SYMBiFACE II addon goes into the lua folder next to RetroVirtualMachine.exe.
SelectDirBrowseLabel=To continue, click Next. To use a different copy of Retro Virtual Machine, click Browse and choose the folder that contains RetroVirtualMachine.exe.

[Tasks]
Name: machine; Description: "Add an Amstrad CPC 6128 with a SYMBiFACE II to RVM's machine list (skipped if RVM already has one). RVM shows ""Expansions > SYMBiFACE II"" in its device list only while a machine with the board is listed."

[Files]
Source: "..\{#Mem}\symbiface2.lua"; DestDir: "{app}\{#Mem}"; Flags: ignoreversion
Source: "..\build\sf2.dll"; DestDir: "{app}\{#Mem}\symbiface2"; Flags: ignoreversion
Source: "sf2setup.ps1"; DestDir: "{app}\{#Mem}\symbiface2"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}\{#Mem}\symbiface2"; Flags: ignoreversion
Source: "..\lua\rvm\machine\amstradcpc\symbiface2\*"; DestDir: "{app}\lua\rvm\machine\amstradcpc\symbiface2"; Flags: ignoreversion recursesubdirs

[Run]
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\{#Mem}\symbiface2\sf2setup.ps1"" register -MachineDir ""{app}\SYMBiFACE II"""; StatusMsg: "Adding a SYMBiFACE II machine to Retro Virtual Machine..."; Tasks: machine; Flags: runhidden
Filename: "{app}\{#Mem}\symbiface2\README.md"; Description: "Show the README"; Flags: postinstall shellexec skipifsilent unchecked
Filename: "{app}\RetroVirtualMachine.exe"; WorkingDir: "{app}"; Description: "Start Retro Virtual Machine"; Flags: postinstall nowait skipifsilent unchecked

[UninstallRun]
; Before the files go: take the board out of RVM's machines, so RVM can still open them
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\{#Mem}\symbiface2\sf2setup.ps1"" unregister"; RunOnceId: "SF2Unregister"; Flags: runhidden

[UninstallDelete]
Type: files; Name: "{app}\{#Mem}\symbiface2\setup-machine.txt"
Type: dirifempty; Name: "{app}\{#Mem}\symbiface2"
Type: dirifempty; Name: "{app}\{#Mem}"
Type: dirifempty; Name: "{app}\lua\rvm\machine\amstradcpc\symbiface2\cpc464"
Type: dirifempty; Name: "{app}\lua\rvm\machine\amstradcpc\symbiface2\cpc6128"
Type: dirifempty; Name: "{app}\lua\rvm\machine\amstradcpc\symbiface2"

[Code]
const
  RvmExe = 'RetroVirtualMachine.exe';
  DRIVE_FIXED = 3;

var
  FoundDirs: TArrayOfString;
  FoundHow: TArrayOfString;

function GetDriveType(lpRootPathName: string): UINT;
  external 'GetDriveTypeW@kernel32.dll stdcall';

function HasRvm(Dir: string): Boolean;
begin
  Result := (Dir <> '') and FileExists(AddBackslash(Dir) + RvmExe);
end;

procedure AddFound(Dir, How: string);
var
  I, N: Integer;
begin
  if not HasRvm(Dir) then Exit;
  Dir := RemoveBackslashUnlessRoot(Dir);
  N := GetArrayLength(FoundDirs);
  for I := 0 to N - 1 do
    if CompareText(FoundDirs[I], Dir) = 0 then Exit;
  SetArrayLength(FoundDirs, N + 1);
  SetArrayLength(FoundHow, N + 1);
  FoundDirs[N] := Dir;
  FoundHow[N] := How;
end;

{ Folders to look in, up to Depth levels below Dir }
procedure ScanDir(Dir: string; Depth: Integer; How: string);
var
  F: TFindRec;
  Name: string;
begin
  if not DirExists(Dir) then Exit;
  AddFound(Dir, How);
  if Depth <= 0 then Exit;
  if FindFirst(AddBackslash(Dir) + '*', F) then
  try
    repeat
      Name := F.Name;
      if (F.Attributes and FILE_ATTRIBUTE_DIRECTORY <> 0) and
         (F.Attributes and FILE_ATTRIBUTE_REPARSE_POINT = 0) and
         (Name <> '.') and (Name <> '..') and (Copy(Name, 1, 1) <> '$') and
         (CompareText(Name, 'Windows') <> 0) and (CompareText(Name, 'System Volume Information') <> 0) and
         (CompareText(Name, 'ProgramData') <> 0) and (CompareText(Name, 'node_modules') <> 0) then
        ScanDir(AddBackslash(Dir) + Name, Depth - 1, How);
    until not FindNext(F);
  finally
    FindClose(F);
  end;
end;

{ 1. A running RVM, through WMI }
function RvmProcesses(Collect: Boolean): Integer;
var
  Locator, Service, Items, Item: Variant;
  I: Integer;
begin
  Result := 0;
  try
    Locator := CreateOleObject('WbemScripting.SWbemLocator');
    Service := Locator.ConnectServer('.', 'root\CIMV2');
    Items := Service.ExecQuery('SELECT ExecutablePath FROM Win32_Process WHERE Name = ''' + RvmExe + '''');
    Result := Items.Count;
    if Collect then
      for I := 0 to Items.Count - 1 do
      begin
        Item := Items.ItemIndex(I);
        if not VarIsNull(Item.ExecutablePath) then
          AddFound(ExtractFileDir(Item.ExecutablePath), 'it is running');
      end;
  except
  end;
end;

{ 2. Shortcuts to RetroVirtualMachine.exe }
procedure ScanShortcuts(Dir: string; Depth: Integer; Shell: Variant);
var
  F: TFindRec;
  Target: string;
begin
  if not DirExists(Dir) then Exit;
  if FindFirst(AddBackslash(Dir) + '*', F) then
  try
    repeat
      if (F.Name = '.') or (F.Name = '..') then Continue;
      if F.Attributes and FILE_ATTRIBUTE_DIRECTORY <> 0 then
      begin
        if Depth > 0 then ScanShortcuts(AddBackslash(Dir) + F.Name, Depth - 1, Shell);
      end
      else if CompareText(ExtractFileExt(F.Name), '.lnk') = 0 then
      begin
        try
          Target := Shell.CreateShortcut(AddBackslash(Dir) + F.Name).TargetPath;
          if CompareText(ExtractFileName(Target), RvmExe) = 0 then
            AddFound(ExtractFileDir(Target), 'a shortcut points to it');
        except
        end;
      end;
    until not FindNext(F);
  finally
    FindClose(F);
  end;
end;

{ 3. Folders named in RVM's own settings (machine list, last folder): RVM is often next to them }
procedure ScanRvmSettings(FileName: string);
var
  S: AnsiString;
  Text, P, Dir: string;
  I, J, Up: Integer;
begin
  if not LoadStringFromFile(FileName, S) then Exit;
  Text := String(S);
  I := 1;
  while I <= Length(Text) do
  begin
    if Text[I] = '''' then
    begin
      J := I + 1;
      P := '';
      while (J <= Length(Text)) and (Text[J] <> '''') do
      begin
        if (Text[J] = '\') and (J < Length(Text)) then J := J + 1;
        P := P + Text[J];
        J := J + 1;
      end;
      StringChangeEx(P, '/', '\', True);
      if (Length(P) > 2) and (P[2] = ':') then
      begin
        if DirExists(P) then Dir := P else Dir := ExtractFileDir(P);
        for Up := 0 to 3 do
        begin
          AddFound(Dir, 'RVM''s settings mention it');
          Dir := ExtractFileDir(RemoveBackslashUnlessRoot(Dir));
        end;
      end;
      I := J + 1;
    end
    else
      I := I + 1;
  end;
end;

procedure FindRvm;
var
  Shell: Variant;
  Cfg, Home: string;
  C: Integer;
begin
  RvmProcesses(True);
  try
    Shell := CreateOleObject('WScript.Shell');
    ScanShortcuts(ExpandConstant('{userdesktop}'), 1, Shell);
    ScanShortcuts(ExpandConstant('{commondesktop}'), 1, Shell);
    ScanShortcuts(ExpandConstant('{userprograms}'), 3, Shell);
    ScanShortcuts(ExpandConstant('{commonprograms}'), 3, Shell);
  except
  end;
  Cfg := ExpandConstant('{userappdata}\Retro Virtual Machine v2.x');
  ScanRvmSettings(Cfg + '\machines.lson');
  ScanRvmSettings(Cfg + '\options.lson');
  { 4. Common folders }
  Home := GetEnv('USERPROFILE');
  ScanDir(ExpandConstant('{commonpf64}'), 2, 'found in Program Files');
  ScanDir(ExpandConstant('{commonpf32}'), 2, 'found in Program Files');
  ScanDir(ExpandConstant('{localappdata}\Programs'), 2, 'found in your programs folder');
  ScanDir(Home + '\Downloads', 2, 'found in Downloads');
  ScanDir(ExpandConstant('{userdesktop}'), 2, 'found on the desktop');
  ScanDir(ExpandConstant('{userdocs}'), 2, 'found in Documents');
  { 5. Local drives, two levels deep, only if nothing else turned up }
  if GetArrayLength(FoundDirs) = 0 then
    for C := Ord('C') to Ord('Z') do
      if GetDriveType(Chr(C) + ':\') = DRIVE_FIXED then
        ScanDir(Chr(C) + ':\', 2, 'found on drive ' + Chr(C) + ':');
end;

function InitializeSetup(): Boolean;
begin
  FindRvm;
  Result := True;
end;

function GetDefaultDir(Param: string): string;
begin
  if GetArrayLength(FoundDirs) > 0 then
    Result := FoundDirs[0]
  else
    Result := ExpandConstant('{sd}\');
end;

procedure InitializeWizard;
var
  I: Integer;
  S: string;
begin
  if GetArrayLength(FoundDirs) = 0 then
    S := 'Setup could not find Retro Virtual Machine on this computer.' + #13#10 +
         'Click Browse and choose the folder that contains RetroVirtualMachine.exe.'
  else
  begin
    S := 'Setup found Retro Virtual Machine here (' + FoundHow[0] + '). The addon will be installed into it.';
    if GetArrayLength(FoundDirs) > 1 then
    begin
      S := S + #13#10 + 'Other copies found:';
      for I := 1 to GetArrayLength(FoundDirs) - 1 do
        S := S + #13#10 + '  ' + FoundDirs[I];
    end;
  end;
  WizardForm.SelectDirLabel.Caption := S;
  Log('RVM detection: ' + S);
end;

function RvmIsRunning: Boolean;
begin
  Result := RvmProcesses(False) > 0;
end;

{ RVM rewrites its machine list when it exits and keeps the addon DLL open: it must be closed }
function WaitForRvmClosed: Boolean;
begin
  Result := True;
  { /NORVMCHECK: for scripted installs that take care of this themselves }
  if ExpandConstant('{param:NORVMCHECK|0}') <> '0' then Exit;
  if Pos('/NORVMCHECK', Uppercase(GetCmdTail)) > 0 then Exit;
  while RvmIsRunning do
    if SuppressibleMsgBox('Retro Virtual Machine is running. Close it (save your machines first), then click Retry.',
                          mbInformation, MB_RETRYCANCEL, IDCANCEL) = IDCANCEL then
    begin
      Result := False;
      Exit;
    end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = wpSelectDir then
  begin
    if not HasRvm(WizardDirValue) then
    begin
      SuppressibleMsgBox('RetroVirtualMachine.exe is not in this folder:' + #13#10 + WizardDirValue + #13#10#13#10 +
                         'Choose the folder that contains Retro Virtual Machine 2.x.', mbError, MB_OK, IDOK);
      Result := False;
    end;
  end
  else if CurPageID = wpReady then
    Result := WaitForRvmClosed;
end;

function InitializeUninstall(): Boolean;
begin
  Result := WaitForRvmClosed;
end;
