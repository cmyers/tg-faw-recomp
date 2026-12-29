; Inno Setup script for the recompiled Top Gun: Fire at Will (native 64-bit, no hypervisor).
; Ships only our own programs: the runtime (topgun.exe), the setup helper (tgsetup.exe), the
; recompiler (tgrc.exe, fixes.txt, include\rt.h, topgun.def, libtopgun.a), MinGW-w64 gcc (gcc\, trimmed
; by build_gcc.sh) and TinyCC (tcc\, used if gcc fails). During setup the
; player points it at their own Top Gun CDs (disc images, a zip holding them, the discs, or the
; REL586.EXE of an installed copy); "tgsetup.exe /install" copies the game into {app}\game,
; applies their 1.1 update if given, and recompiles their REL586.EXE into {app}\game.dll on this PC.
; No game data, no 1.1 patch and no code generated from the game is in this installer.
; It installs next to the earlier hypervisor (tgvm) version, if present (own AppId and folder).
; Build: recomp/build_dist.sh in WSL (writes tgrc_dist\ next to the repository), then
; ISCC.exe topgun_rc.iss (writes TopGunFireAtWill-Recompiled-Setup.exe there), then delete tgrc_dist\.

#define AppName "Top Gun: Fire at Will (Recompiled)"
#define AppVersion "0.6.4"
#define ShortName "Top Gun - Fire at Will"
#define Dist "..\..\..\tgrc_dist"

[Setup]
AppId={{69E0B825-954D-4BAC-B832-C262C6A7E7B0}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=Unofficial Windows port
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\Top Gun Fire at Will Recompiled
; no colon: the Start menu folder is a folder name
DefaultGroupName={#ShortName} (Recompiled)
DisableProgramGroupPage=yes
OutputDir=..\..\..
OutputBaseFilename=TopGunFireAtWill-Recompiled-Setup-{#AppVersion}
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; per-user, so the install folder (game, game.dll, saves and settings) is the player's to write
PrivilegesRequired=lowest
MinVersion=10.0.17763
WizardStyle=modern
UninstallDisplayIcon={app}\topgun.exe
UninstallDisplayName={#AppName}
; the game copied from the CDs is about 1 GB; recompiling needs about 100 MB in %TEMP% for a minute
ExtraDiskSpaceRequired=1150000000

[Files]
Source: "{#Dist}\gcc\*"; DestDir: "{app}\gcc"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#Dist}\tcc\*"; DestDir: "{app}\tcc"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#Dist}\libtopgun.a"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Dist}\include\rt.h"; DestDir: "{app}\include"; Flags: ignoreversion
Source: "{#Dist}\tgrc.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Dist}\fixes.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Dist}\topgun.def"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Dist}\tgsetup.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "README.txt"; DestDir: "{app}"; Flags: isreadme
; last: the game is copied and recompiled once every other file is in place, so the shortcuts below
; can use the game's own icon (TOPGUN.ICO from the player's CD)
Source: "{#Dist}\topgun.exe"; DestDir: "{app}"; Flags: ignoreversion; AfterInstall: CopyGame

[Icons]
Name: "{group}\{#ShortName}"; Filename: "{app}\topgun.exe"; WorkingDir: "{app}"; IconFilename: "{code:GameIcon}"; Check: HaveGameIcon
Name: "{group}\{#ShortName}"; Filename: "{app}\topgun.exe"; WorkingDir: "{app}"; Check: not HaveGameIcon
Name: "{group}\Add CD 2"; Filename: "{app}\tgsetup.exe"; Parameters: "/cd2"; WorkingDir: "{app}"
Name: "{group}\Read me"; Filename: "{app}\README.txt"
Name: "{group}\Reference card"; Filename: "{app}\Reference card.pdf"; Check: HaveRefCard
Name: "{autodesktop}\{#ShortName} (Recompiled)"; Filename: "{app}\topgun.exe"; WorkingDir: "{app}"; IconFilename: "{code:GameIcon}"; Tasks: desktopicon; Check: HaveGameIcon
Name: "{autodesktop}\{#ShortName} (Recompiled)"; Filename: "{app}\topgun.exe"; WorkingDir: "{app}"; Tasks: desktopicon; Check: not HaveGameIcon

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"

[Run]
Filename: "{app}\topgun.exe"; Description: "Start the game now"; WorkingDir: "{app}"; Flags: postinstall nowait skipifsilent

[UninstallDelete]
; built on this PC from the player's game: never kept after uninstalling
Type: files; Name: "{app}\game.dll"
Type: files; Name: "{app}\game.dll.new"
Type: files; Name: "{app}\tgsetup.log"
Type: files; Name: "{app}\tgrc.log"

[Code]
var
  DiscPage: TInputFileWizardPage;
  GameCopied: Boolean;

function AppDir: String;
begin
  if IsUninstaller then Result := ExpandConstant('{app}') else Result := WizardDirValue;
end;

function GameDir: String;
begin
  Result := AddBackslash(AppDir) + 'game';
end;

{ The game folder of the tgvm version, if it is installed: its REL586.EXE can stand in for CD 1. }
function TgvmGame: String;
var
  Loc: String;
begin
  Result := '';
  if RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{6F1B2E4A-3C55-4E0B-9A3D-7B2C1D0E9F11}_is1', 'InstallLocation', Loc) or
     RegQueryStringValue(HKLM, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{6F1B2E4A-3C55-4E0B-9A3D-7B2C1D0E9F11}_is1', 'InstallLocation', Loc) then
    if FileExists(AddBackslash(Loc) + 'game\REL586.EXE') then Result := AddBackslash(Loc) + 'game\REL586.EXE';
end;

function IsInstalledCopy(const F: String): Boolean;
begin
  Result := CompareText(ExtractFileName(F), 'REL586.EXE') = 0;
end;

{ An image of the other disc next to the one chosen: "... CD1.iso" -> "... CD2.iso" }
function SiblingCD2(const CD1: String): String;
var
  Name, Guess: String;
begin
  Result := '';
  if CompareText(ExtractFileExt(CD1), '.iso') <> 0 then Exit;
  Name := ExtractFileName(CD1);
  Guess := Name;
  StringChangeEx(Guess, 'CD1', 'CD2', True);
  StringChangeEx(Guess, 'cd1', 'cd2', True);
  StringChangeEx(Guess, 'Cd1', 'Cd2', True);
  StringChangeEx(Guess, 'CD 1', 'CD 2', True);
  StringChangeEx(Guess, 'Disc1', 'Disc2', True);
  StringChangeEx(Guess, 'Disk1', 'Disk2', True);
  if (Guess <> Name) and FileExists(ExtractFilePath(CD1) + Guess) then
    Result := ExtractFilePath(CD1) + Guess;
end;

{ The reference card PDF, if the player keeps one next to this setup or next to their CDs }
function FindRefCard(const Dir: String): String;
var
  F: TFindRec;
begin
  Result := '';
  if Dir = '' then Exit;
  if FindFirst(AddBackslash(Dir) + '*.pdf', F) then begin
    try
      repeat
        if (Pos('REFCARD', Uppercase(F.Name)) > 0) or (Pos('REFERENCE', Uppercase(F.Name)) > 0) then begin
          Result := AddBackslash(Dir) + F.Name;
          Exit;
        end;
      until not FindNext(F);
    finally
      FindClose(F);
    end;
  end;
end;

{ The official 1.1 update (TGV11.EXE, or its unpacked TGV11_16.RTP), if the player keeps it next
  to this setup or next to their CDs. Silent installs can name it: /V11="...\TGV11.EXE" }
function FindV11(const Dir: String): String;
var
  F: TFindRec;
begin
  Result := '';
  if Dir = '' then Exit;
  if FileExists(AddBackslash(Dir) + 'TGV11_16.RTP') then begin
    Result := AddBackslash(Dir) + 'TGV11_16.RTP';
    Exit;
  end;
  if FindFirst(AddBackslash(Dir) + 'TGV11*.EXE', F) then begin
    Result := AddBackslash(Dir) + F.Name;
    FindClose(F);
  end;
end;

function V11File: String;
begin
  Result := DiscPage.Values[2];
  if (Result = '') and (DiscPage.Values[0] <> '') and not IsInstalledCopy(DiscPage.Values[0]) then
    Result := FindV11(ExtractFileDir(DiscPage.Values[0]));
end;

function IsImage(const F: String): Boolean;
begin
  Result := (CompareText(ExtractFileExt(F), '.iso') = 0) or (CompareText(ExtractFileExt(F), '.zip') = 0);
end;

procedure InitializeWizard;
begin
  DiscPage := CreateInputFilePage(wpSelectTasks,
    'Your Top Gun CDs',
    'The game is copied from your own CDs. It is not included in this installer.',
    'Choose CD 1 and CD 2: .iso images, a .zip holding them, or a file on the disc. ' +
    'Already installed? Choose its REL586.EXE as CD 1.');
  DiscPage.Add('CD 1:', 'Top Gun disc or game (*.iso;*.zip;INSTALL.EXE;REL586.EXE)|*.iso;*.zip;INSTALL.EXE;REL586.EXE|All files|*.*', '.iso');
  DiscPage.Add('CD 2:', 'Top Gun disc (*.iso;*.zip;INSTALL.EXE)|*.iso;*.zip;INSTALL.EXE|All files|*.*', '.iso');
  DiscPage.Add('Version 1.1 update (optional, TGV11.EXE):', 'Top Gun 1.1 update (TGV11*.EXE;TGV11_16.RTP)|TGV11*.EXE;TGV11_16.RTP|All files|*.*', '.exe');
  { unattended installs: setup.exe /VERYSILENT /CD1="...\Top Gun CD1.iso" [/CD2="..."] [/V11="..."] }
  DiscPage.Values[0] := ExpandConstant('{param:CD1|}');
  DiscPage.Values[1] := ExpandConstant('{param:CD2|}');
  DiscPage.Values[2] := ExpandConstant('{param:V11|}');
  if (DiscPage.Values[0] = '') and (ExpandConstant('{param:CD1|}') = '') and not WizardSilent then DiscPage.Values[0] := TgvmGame;
  if DiscPage.Values[2] = '' then DiscPage.Values[2] := FindV11(ExpandConstant('{src}'));
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = DiscPage.ID then begin
    if (DiscPage.Values[1] = '') and (SiblingCD2(DiscPage.Values[0]) <> '') then
      DiscPage.Values[1] := SiblingCD2(DiscPage.Values[0]);
    if (DiscPage.Values[2] = '') and (DiscPage.Values[0] <> '') and not IsInstalledCopy(DiscPage.Values[0]) then
      DiscPage.Values[2] := FindV11(ExtractFileDir(DiscPage.Values[0]));
    if (DiscPage.Values[2] <> '') and not FileExists(DiscPage.Values[2]) then begin
      MsgBox('That 1.1 update file does not exist.', mbError, MB_OK);
      Result := False;
      Exit;
    end;
    if DiscPage.Values[0] = '' then begin
      if not FileExists(GameDir + '\REL586.EXE') then begin
        MsgBox('Please choose CD 1 (or the REL586.EXE of an installed copy of the game).', mbError, MB_OK);
        Result := False;
      end;
    end else if not FileExists(DiscPage.Values[0]) then begin
      MsgBox('That CD 1 file does not exist.', mbError, MB_OK);
      Result := False;
    end else if (DiscPage.Values[1] <> '') and not FileExists(DiscPage.Values[1]) then begin
      MsgBox('That CD 2 file does not exist.', mbError, MB_OK);
      Result := False;
    end else if (DiscPage.Values[1] = '') and (CompareText(ExtractFileExt(DiscPage.Values[0]), '.iso') = 0) then begin
      MsgBox('Please choose CD 2 as well: the later theaters need its movies and voices.', mbError, MB_OK);
      Result := False;
    end;
  end;
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo, MemoComponentsInfo,
  MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := MemoDirInfo + NewLine + NewLine;
  if DiscPage.Values[0] <> '' then begin
    if IsInstalledCopy(DiscPage.Values[0]) then
      Result := Result + 'Copy the installed game from:' + NewLine + Space + ExtractFileDir(DiscPage.Values[0]) + NewLine
    else begin
      Result := Result + 'Copy the game from:' + NewLine + Space + DiscPage.Values[0] + NewLine;
      if DiscPage.Values[1] <> '' then Result := Result + Space + DiscPage.Values[1] + NewLine
      else if not IsImage(DiscPage.Values[0]) then Result := Result + Space + '(CD 2: setup asks you to swap discs)' + NewLine;
    end;
    Result := Result + 'into:' + NewLine + Space + GameDir + NewLine;
  end;
  if V11File <> '' then
    Result := Result + 'Apply the version 1.1 update from:' + NewLine + Space + V11File + NewLine;
  Result := Result + 'Translate the game''s code for this PC (about a minute).' + NewLine;
  if MemoTasksInfo <> '' then Result := Result + NewLine + MemoTasksInfo;
end;

function GameIcon(Param: String): String;
begin
  Result := GameDir + '\TOPGUN.ICO';
end;

function HaveGameIcon: Boolean;
begin
  Result := FileExists(GameIcon(''));
end;

function HaveRefCard: Boolean;
begin
  Result := FileExists(AddBackslash(AppDir) + 'Reference card.pdf');
end;

procedure CopyGame;
var
  Params, Card: String;
  Code: Integer;
begin
  { a reference card PDF kept next to this setup, next to the CDs or in the installed copy is copied in quietly }
  Card := FindRefCard(ExpandConstant('{src}'));
  if (Card = '') and (DiscPage.Values[0] <> '') then Card := FindRefCard(ExtractFileDir(DiscPage.Values[0]));
  if (Card = '') and (DiscPage.Values[0] <> '') and IsInstalledCopy(DiscPage.Values[0]) then
    Card := FindRefCard(ExtractFileDir(ExtractFileDir(DiscPage.Values[0])));
  if Card <> '' then FileCopy(Card, AddBackslash(AppDir) + 'Reference card.pdf', False);
  WizardForm.ProgressGauge.Style := npbstMarquee;
  if DiscPage.Values[0] <> '' then begin
    WizardForm.StatusLabel.Caption := 'Copying the game and preparing it for this PC (a few minutes)...';
    Params := '/install "' + DiscPage.Values[0] + '"';
    if DiscPage.Values[1] <> '' then Params := Params + ' "' + DiscPage.Values[1] + '"';
    if V11File <> '' then Params := Params + ' /patch "' + V11File + '"';
  end else if V11File <> '' then begin
    { the game is installed already: apply the 1.1 update (tgsetup recompiles after it) }
    WizardForm.StatusLabel.Caption := 'Applying the version 1.1 update...';
    Params := '/patch "' + V11File + '"';
  end else begin
    { the game is installed already: rebuild game.dll for this version of the programs }
    WizardForm.StatusLabel.Caption := 'Preparing the game for this PC (about a minute)...';
    Params := '/compile';
  end;
  if Exec(ExpandConstant('{app}\tgsetup.exe'), Params, ExpandConstant('{app}'), SW_SHOWNORMAL, ewWaitUntilTerminated, Code) and (Code = 0) then
    GameCopied := True
  else if Code = 2 then
    SuppressibleMsgBox('The game was copied, but preparing it for this PC failed (see tgsetup.log in the install folder). ' +
           'Starting the game tries again.', mbError, MB_OK, IDOK)
  else
    SuppressibleMsgBox('The game could not be copied from those files (they may not be Top Gun: Fire at Will CD 1). ' +
           'See tgsetup.log in the install folder.', mbError, MB_OK, IDOK);
  WizardForm.ProgressGauge.Style := npbstNormal;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then begin
    if DirExists(GameDir) then
      if SuppressibleMsgBox('Also delete the game copied from your CDs, your saved games and settings?' + #13#10 + GameDir,
                mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES then begin
        DelTree(GameDir, True, True, True);
        DeleteFile(AddBackslash(AppDir) + 'tgvm.ini');
      end;
    DeleteFile(AddBackslash(AppDir) + 'Reference card.pdf');
    RemoveDir(AppDir);
  end;
end;
