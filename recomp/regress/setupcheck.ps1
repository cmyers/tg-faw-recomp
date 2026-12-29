# Regression check for tgsetup.exe (Windows): runs two builds the same way and compares them.
# Headless and muted (TG_HEADLESS=1, TG_MUTE=1): never opens a window or plays sound. Works on a
# scratch copy of the game; never touches an installed game or AppData.
#   recomp\regress\setupcheck.ps1 [-BaseSetup path] [-HeadSetup path]
# BaseSetup/HeadSetup default to the builds recomp/regress/regress.sh makes in WSL (~/reg/{base,head}/dist).
# Check: tgsetup.exe /patch applies the 1.1 update in the real-mode interpreter (dosrun.c, rmcpu.c)
# and makes the "EXIT" menu label (TOPGUN_TGVM.RES): REL586.EXE and REL586_8.EXE byte-identical
# between the builds and equal to 1.1, TOPGUN_TGVM.RES identical. The /compile it goes on to fails
# here (no tgrc.exe or compiler next to it), which does not matter.
# It also stages the game copy ($Work\pristine), the 1.1 update and topgun_sb16.ini that
# instsmoke.ps1 and winsmoke.ps1 use.
# The inputs are WSL paths, copied over by WSL itself (reading \\wsl.localhost from Windows is very slow).
param(
    [string]$BaseSetup = "/root/reg/base/dist/tgsetup.exe",
    [string]$HeadSetup = "/root/reg/head/dist/tgsetup.exe",
    [string]$Game = "/root/reg/game",
    [string]$V11 = "/root/tg/v11/REL586_v11.EXE",
    [string]$Ini16 = "/root/tg/v11/topgun_sb16.ini",   # a TOPGUN.INI with Sound Blaster 16 sound, for instsmoke.ps1
    [string]$PatchDir = "/root/tg/v11",          # the 1.1 update's files: TGV11_16.RTP, TGV11_8.RTP, $$DOIT$$.EXE
    [string]$Work = "$env:TEMP\tgvm_regress")
$ErrorActionPreference = "Stop"
$fails = 0
function Pass($m) { "PASS $m" }
function Fail($m) { "FAIL $m"; $script:fails++ }

New-Item -ItemType Directory -Force $Work | Out-Null
$pristine = "$Work\pristine"
$w = "/mnt/" + $Work.Substring(0, 1).ToLower() + ($Work.Substring(2) -replace "\\", "/")
$stage = "set -e`ncd '$w'`n[ -f pristine/REL586.EXE ] || { rm -rf pristine; cp -r '$Game' pristine; find pristine -type l -delete; }`n" +
         "cp '$V11' REL586_v11.EXE; cp '$Ini16' topgun_sb16.ini`n" +
         "cp '$BaseSetup' base_setup.exe; cp '$HeadSetup' head_setup.exe`n" +
         "mkdir -p v11patch; cp '$PatchDir/TGV11_16.RTP' '$PatchDir/TGV11_8.RTP' '$PatchDir/`$`$DOIT`$`$.EXE' v11patch/`n"
[IO.File]::WriteAllText("$Work\stage.sh", $stage)
wsl -d Ubuntu -- bash "$w/stage.sh"
if ($LASTEXITCODE) { throw "staging the inputs failed" }

$run = "$Work\run"          # every run in the same folder: the same paths in logs and files
function Clear-TG { Get-ChildItem Env: | Where-Object { $_.Name -like "TG_*" } | ForEach-Object { Remove-Item "Env:$($_.Name)" } }
# one run of tree $t ("base"/"head"): fresh game copy, then tgsetup.exe with these arguments
function Invoke-Setup($t, $name, [string[]]$args_) {
    if (Test-Path $run) { Remove-Item -Recurse -Force $run }
    New-Item -ItemType Directory -Force $run | Out-Null
    robocopy $pristine "$run\game" /E /R:0 /W:0 /NFL /NDL /NJH /NJS /NP | Out-Null
    Copy-Item "$Work\${t}_setup.exe" "$run\tgsetup.exe"
    Clear-TG
    $env:TG_HEADLESS = "1"; $env:TG_MUTE = "1"
    Push-Location $run
    $p = Start-Process -FilePath "$run\tgsetup.exe" -ArgumentList $args_ -Wait -PassThru
    Pop-Location
    Clear-TG
    $out = "$Work\out\$t\$name"
    if (Test-Path $out) { Remove-Item -Recurse -Force $out }
    New-Item -ItemType Directory -Force $out | Out-Null
    Get-ChildItem $run | Where-Object { $_.Name -ne "game" } | ForEach-Object { Copy-Item -Recurse $_.FullName $out }
    "exit $($p.ExitCode)" | Set-Content "$out\exit.txt"
}

$h = @{}
foreach ($t in "base", "head") {
    Invoke-Setup $t "setup_patch" @("/patch", "`"$Work\v11patch\TGV11_16.RTP`"")
    $h[$t] = (Get-FileHash "$run\game\REL586.EXE" -Algorithm MD5).Hash + " " + (Get-FileHash "$run\game\REL586_8.EXE" -Algorithm MD5).Hash
    if (Test-Path "$run\game\TOPGUN_TGVM.RES") { $h[$t] += " " + (Get-FileHash "$run\game\TOPGUN_TGVM.RES" -Algorithm MD5).Hash }
    else { $h[$t] += " no-menufix" }
}
$v11 = (Get-FileHash "$Work\REL586_v11.EXE" -Algorithm MD5).Hash
if ($h.base -eq $h.head -and $h.head.StartsWith($v11) -and -not $h.head.EndsWith("no-menufix")) {
    Pass "tgsetup /patch: 1.1 update (interpreted) and menu fix identical ($($h.head.Substring(0, 12)) = 1.1)"
} else { Fail "tgsetup /patch: base $($h.base), head $($h.head), 1.1 $v11" }
"tgsetup regress: $fails failed"
exit [int]($fails -gt 0)
