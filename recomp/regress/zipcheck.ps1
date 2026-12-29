# Check of the zip version (build_zip.sh; Windows, headless and muted, a scratch folder only).
#   recomp\regress\zipcheck.ps1 -Zip <zip> [-Work <folder>]                  made-up discs: messages, unpacking, settings
#   recomp\regress\zipcheck.ps1 -Zip <zip> -Cd1 <folder> -Cd2 <folder>       and a real game: copy both discs' files in
#                                                                            as a player would, start topgun.exe, fly
# The first form needs no game, so GitHub runs it on every build (.github/workflows/installer.yml).
param([Parameter(Mandatory)][string]$Zip, [string]$Work = "$env:TEMP\tg_zipcheck", [string]$Cd1 = "", [string]$Cd2 = "")
$ErrorActionPreference = "Stop"
if (Test-Path $Work) { throw "$Work exists already: name a new folder with -Work" }
New-Item -ItemType Directory $Work | Out-Null
$Zip = (Resolve-Path $Zip).Path
& "$env:SystemRoot\System32\tar.exe" -xf $Zip -C $Work
if ($LASTEXITCODE) { throw "cannot unpack $Zip" }
$app = "$Work\Top Gun Fire at Will Recompiled"; $game = "$app\game"
Get-ChildItem Env: | Where-Object { $_.Name -like "TG_*" } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$env:TG_HEADLESS = "1"; $env:TG_MUTE = "1"
$script:bad = 0
function Check($what, $ok) { "$(if ($ok) { 'ok  ' } else { 'FAIL' })  $what"; if (-not $ok) { $script:bad++ } }
function Start-Game($exe = "topgun.exe", $arg = @()) {
    Remove-Item "$app\tgsetup.log" -ErrorAction SilentlyContinue
    $o = @{ FilePath = "$app\$exe"; WorkingDirectory = $app; Wait = $true; PassThru = $true }
    if ($arg) { $o.ArgumentList = $arg }
    $script:code = (Start-Process @o).ExitCode
    $script:log = if (Test-Path "$app\tgsetup.log") { Get-Content -Raw "$app\tgsetup.log" } else { "" }
}
function Disc($dir, $n) { New-Item -ItemType Directory -Force $dir | Out-Null; Set-Content "$dir\DISK.ID" "DISK $n Created: test" }

if (-not $Cd1) {
    Start-Game
    Check "empty game folder: says what to copy" ($code -ne 0 -and $log -match "isn't here yet" -and $log -match "Copy everything")
    Disc $game 2; Start-Game
    Check "CD 2 in CD 1's place: says so" ($code -ne 0 -and $log -match "holds CD 2's files")
    # CD 1 with an INSTALL.RES that is a zip, read-only as files from a CD can be
    Disc $game 1
    $t = New-Item -ItemType Directory "$Work\res\DATA"
    Set-Content "$Work\res\REL586.EXE" "not a real program"; Set-Content "$t\UIROOMS.DAT" "x"
    Compress-Archive "$Work\res\*" "$Work\res.zip"; Move-Item "$Work\res.zip" "$game\INSTALL.RES"
    Set-Content "$game\INSTALL.INI" "Audio=NONE`r`nMASTER_VOLUME=9`r`nPATH=X:\"
    Get-ChildItem $game -File | ForEach-Object { $_.IsReadOnly = $true }
    Disc "$game\CD2" 2
    Start-Game
    Check "INSTALL.RES unpacked" ((Test-Path "$game\REL586.EXE") -and (Test-Path "$game\DATA\UIROOMS.DAT"))
    Check "files writable" (-not (Get-Item "$game\INSTALL.INI").IsReadOnly)
    $ini = Get-Content "$game\TOPGUN.INI" -ErrorAction SilentlyContinue
    Check "TOPGUN.INI written" ($ini -contains "Audio=SB16" -and $ini -contains "MASTER_VOLUME=5" -and $ini -contains "PATH=C:\TOPGUN")
    Check "goes on to translate the game (this one can't be)" ($code -ne 0 -and $log -match "tgrc.exe")
    if ($bad) { $log }
} else {
    robocopy $Cd1 $game /E /R:0 /W:0 /NFL /NDL /NJH /NJS /NP | Out-Null
    robocopy $Cd2 "$game\CD2" /E /R:0 /W:0 /NFL /NDL /NJH /NJS /NP | Out-Null
    # the first start, as the player would do it (TG_LOG would send both programs' logs to one file)
    $env:TG_SECONDS = "5"; $t = Get-Date
    Start-Game
    "first start: exit $code after $([int]((Get-Date) - $t).TotalSeconds) s"
    Check "game.dll built with gcc" ((Test-Path "$app\game.dll") -and $log -match "compiled with gcc")
    if (-not (Test-Path "$app\game.dll")) { $log }
    $built = (Get-Item "$app\game.dll" -ErrorAction SilentlyContinue).LastWriteTime
    # the second: the flight route of instsmoke.ps1
    $env:TG_SECONDS = "40"; $env:TG_FPS = "60"; $env:TG_SHOTS = "1"; $env:TG_LOG = "$app\run.log"
    $env:TG_KEYS = "8:0x01:0.1;12:0x01:0.1;32:0x48:2"
    $env:TG_INPUT = "15:300,270,0;15.3:320,275,0;15.6:320,275,1;15.9:320,275,0;19:470,240,0;19.4:478,240,0;19.7:478,240,1;20.0:478,240,0;25:540,455,0;25.4:545,460,0;25.7:545,460,1;26.0:545,460,0"
    Start-Game
    "topgun.exe: exit $code; REL586.EXE $((Get-Item "$game\REL586.EXE" -ErrorAction SilentlyContinue).Length) bytes; screenshots $((Get-ChildItem "$app\shots" -ErrorAction SilentlyContinue).Count)"
    Check "game.dll not built again" ((Get-Item "$app\game.dll" -ErrorAction SilentlyContinue).LastWriteTime -eq $built)
    Check "EXIT label" (Test-Path "$game\TOPGUN_TGVM.RES")
    Check "TOPGUN.INI written" (Test-Path "$game\TOPGUN.INI")
    Select-String -Path "$app\run.log" -Pattern "perf t=35|stop:|crash|no recompiled" | ForEach-Object { $_.Line.Substring(0, [Math]::Min(140, $_.Line.Length)) }
}
Get-ChildItem Env: | Where-Object { $_.Name -like "TG_*" } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
"scratch folder: $Work"
if ($bad) { exit 1 }
