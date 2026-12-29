# Windows smoke run of recompiled-game builds (headless, muted): the flight route with sound
# recorded (TG_WAV), for builds regress.sh made in WSL (build.sh win). Real time, so not exact:
# it shows the run reaches flight, the frames drawn and the sound level per 5 s next to each other.
#   recomp\regress\winsmoke.ps1 [-Builds base,head] [-Runs 1]
# Builds: names of ~/reg/<name>/rcwin/tgrc_game.exe; the game comes from setupcheck.ps1's copy.
param([string]$Builds = "head", [int]$Runs = 1, [int]$Seconds = 40, [string]$Work = "$env:TEMP\tgvm_regress")
$ErrorActionPreference = "Stop"
$pristine = "$Work\pristine"
if (-not (Test-Path "$pristine\REL586.EXE")) { throw "no game copy in ${pristine}: run recomp\regress\setupcheck.ps1 first" }
$w = "/mnt/" + $Work.Substring(0, 1).ToLower() + ($Work.Substring(2) -replace "\\", "/")
foreach ($b in $Builds -split ",") {
    [IO.File]::WriteAllText("$Work\stage_rc.sh", "set -e`ncp ~/reg/$b/rcwin/tgrc_game.exe '$w/rc_$b.exe'`ncp ~/tg/v11/topgun_sb16.ini '$w/topgun_sb16.ini'`n")
    wsl -d Ubuntu -- bash "$w/stage_rc.sh"
}
$keys = "8:0x01:0.1;12:0x01:0.1;32:0x48:2"
$mouse = "15:300,270,0;15.3:320,275,0;15.6:320,275,1;15.9:320,275,0;19:470,240,0;19.4:478,240,0;19.7:478,240,1;20.0:478,240,0;25:540,455,0;25.4:545,460,0;25.7:545,460,1;26.0:545,460,0"
for ($i = 1; $i -le $Runs; $i++) {
    foreach ($b in $Builds -split ",") {
        $run = "$Work\rcrun"
        if (Test-Path $run) { Remove-Item -Recurse -Force $run }
        New-Item -ItemType Directory -Force $run | Out-Null
        robocopy $pristine "$run\game" /E /R:0 /W:0 /NFL /NDL /NJH /NJS /NP | Out-Null
        Copy-Item "$Work\rc_$b.exe" "$run\tgrc_game.exe"
        Get-ChildItem Env: | Where-Object { $_.Name -like "TG_*" } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
        $env:TG_HEADLESS = "1"; $env:TG_MUTE = "1"; $env:TG_SECONDS = "$Seconds"; $env:TG_FPS = "60"; $env:TG_SHOTS = "1"
        $env:TG_KEYS = $keys; $env:TG_INPUT = $mouse; $env:TG_WAV = "$run\out.wav"; $env:TG_LOG = "$run\run.log"; $env:TG_INI = "$Work\topgun_sb16.ini"
        Push-Location $run
        $p = Start-Process -FilePath "$run\tgrc_game.exe" -ArgumentList "`"$run\game`"" -Wait -PassThru
        Pop-Location
        Get-ChildItem Env: | Where-Object { $_.Name -like "TG_*" } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
        # sound level (RMS) per 5 s from the WAV, and the log's perf lines
        $bytes = [IO.File]::ReadAllBytes("$run\out.wav"); $n = ($bytes.Length - 44) / 2; $per = 44100 * 2 * 5; $lv = @()
        for ($s = 0; $s + $per -le $n; $s += $per) { $sum = 0.0; for ($k = $s; $k -lt $s + $per; $k += 37) { $v = [BitConverter]::ToInt16($bytes, 44 + 2 * $k); $sum += $v * $v }; $lv += [int][Math]::Sqrt($sum / ($per / 37)) }
        $perf = Select-String -Path "$run\run.log" -Pattern "perf t=(\d+)\S* frames=(\d+)" | ForEach-Object { "$($_.Matches[0].Groups[1].Value)s:$($_.Matches[0].Groups[2].Value)" }
        "${b} run ${i}: exit $($p.ExitCode); shots $((Get-ChildItem "$run\shots").Count); frames $($perf -join ' '); sound RMS per 5 s: $($lv -join ' ')"
        Copy-Item "$run\run.log" "$Work\rcrun_${b}_$i.log" -Force
    }
}
