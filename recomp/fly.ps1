# Scripted test of the recompiled game (Windows build), headless and silent: skip both intro
# movies, Instant Action -> Duck Shoot -> Take Off, then hold keypad 8.
#   recomp\fly.ps1 -Exe <tgrc_game.exe> -Game <copy of the game folder> [-Seconds 40] [-Out <folder>]
param([Parameter(Mandatory)][string]$Exe, [Parameter(Mandatory)][string]$Game, [int]$Seconds = 40, [string]$Out = "$env:TEMP\tgrc_fly")
New-Item -ItemType Directory -Force $Out | Out-Null
Set-Location $Out
Remove-Item -Recurse -Force shots -ErrorAction SilentlyContinue
$env:TG_HEADLESS = "1"; $env:TG_SECONDS = "$Seconds"; $env:TG_FPS = "60"; $env:TG_SHOTS = "1"; $env:TG_LOG = "$Out\run.log"
$env:TG_KEYS = "8:0x01:0.1;12:0x01:0.1;32:0x48:2"
$env:TG_INPUT = "15:300,270,0;15.3:320,275,0;15.6:320,275,1;15.9:320,275,0;19:470,240,0;19.4:478,240,0;19.7:478,240,1;20.0:478,240,0;25:540,455,0;25.4:545,460,0;25.7:545,460,1;26.0:545,460,0"
$p = Start-Process -FilePath $Exe -ArgumentList "`"$Game`"" -Wait -PassThru
"exit $($p.ExitCode)"
Select-String -Path run.log -Pattern "perf t=|stop:|crash|no recompiled|NOT IMPL|unimplemented" | Select-Object -Last 10 | ForEach-Object { $_.Line }
