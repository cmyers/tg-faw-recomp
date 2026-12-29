# Installed-layout test of the recompiled game's distribution (Windows; headless and muted, scratch
# folder only, never an installed game): copy tgrc_dist\ and a game copy into a folder as the
# installer would, run tgsetup.exe /compile (game.dll with the bundled gcc, or TinyCC with -NoGcc),
# then topgun.exe over the flight route with sound recorded. Optionally /patch first (1.1 update).
#   recomp\regress\instsmoke.ps1 [-Dist <tgrc_dist>] [-NoGcc] [-Patch] [-Wide 0]
# The game copy and 1.1 update come from recomp\regress\setupcheck.ps1 (run that once first).
param([string]$Dist = "$PSScriptRoot\..\..\..\tgrc_dist", [string]$Work = "$env:TEMP\tgvm_regress",
      [switch]$NoGcc, [switch]$Patch, [string]$Wide = "")
$ErrorActionPreference = "Stop"
if (-not (Test-Path "$Work\pristine\REL586.EXE")) { throw "no game copy in $Work\pristine: run recomp\regress\setupcheck.ps1 first" }
$app = "$Work\inst"
if (Test-Path $app) { Remove-Item -Recurse -Force $app }
robocopy $Dist $app /E /R:0 /W:0 /NFL /NDL /NJH /NJS /NP | Out-Null
if ($NoGcc) { Remove-Item -Recurse -Force "$app\gcc" }
robocopy "$Work\pristine" "$app\game" /E /R:0 /W:0 /NFL /NDL /NJH /NJS /NP | Out-Null
function Clear-TG { Get-ChildItem Env: | Where-Object { $_.Name -like "TG_*" } | ForEach-Object { Remove-Item "Env:$($_.Name)" } }
Clear-TG
$env:TG_HEADLESS = "1"; $env:TG_MUTE = "1"
$a = if ($Patch) { @("/patch", "`"$Work\v11patch\TGV11_16.RTP`"") } else { @("/compile") }
$t = Get-Date
$p = Start-Process -FilePath "$app\tgsetup.exe" -ArgumentList $a -Wait -PassThru
"tgsetup $($a -join " "): exit $($p.ExitCode) in $([int]((Get-Date) - $t).TotalSeconds) s; game.dll $((Get-Item "$app\game.dll" -ErrorAction SilentlyContinue).Length) bytes; REL586.EXE $((Get-Item "$app\game\REL586.EXE").Length) bytes"
$env:TG_SECONDS = "40"; $env:TG_FPS = "60"; $env:TG_SHOTS = "1"; $env:TG_LOG = "$app\run.log"; $env:TG_WAV = "$app\out.wav"
$env:TG_INI = "$Work\topgun_sb16.ini"
if ($Wide -ne "") { $env:TG_WIDE = $Wide }
$env:TG_KEYS = "8:0x01:0.1;12:0x01:0.1;32:0x48:2"
$env:TG_INPUT = "15:300,270,0;15.3:320,275,0;15.6:320,275,1;15.9:320,275,0;19:470,240,0;19.4:478,240,0;19.7:478,240,1;20.0:478,240,0;25:540,455,0;25.4:545,460,0;25.7:545,460,1;26.0:545,460,0"
Push-Location $app
$p = Start-Process -FilePath "$app\topgun.exe" -Wait -PassThru
Pop-Location
Clear-TG
"topgun.exe: exit $($p.ExitCode); screenshots $((Get-ChildItem "$app\shots" -ErrorAction SilentlyContinue).Count); wav $((Get-Item "$app\out.wav" -ErrorAction SilentlyContinue).Length) bytes"
Select-String -Path "$app\run.log" -Pattern "widescreen|perf t=35|stop:|crash|no recompiled" | ForEach-Object { $_.Line.Substring(0, [Math]::Min(140, $_.Line.Length)) }
