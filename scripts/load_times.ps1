# (fastload) Load times on the owner's settings (notes/loading.md): one headless game run, the load timeline of
# PS2_LOAD_LOG (runtime/load_log.c) and the Reimagined "first 3D frame" lines (PS2_AI_POPLOG), wall seconds.
#   scripts\load_times.ps1 [-Exe <sly2.exe>] [-Tag t] [-Intro skip|show] [-NoTravel] [-Seed <texture cache dir>]
# Steps: start (boot) -> title screen; START (Resume Game: an episode 2 save, warp.py, m2_boardroom_brawl available) ->
# the ep2 hub; then, through PS2_TASK_FILE (runtime/warp.c level travel, the game's own functions): start the job
# (j1588:10, as the game does from another level) -> job level; back to the hub (w8); a level change to the ep1 hub (w2).
# -Retry: an episode 1 save starting Neyla's chase; Sly stands still -> "Job Failed" -> X = the retry (the death mask /
# retry path). -Play: in the hub pause -> Save and Quit to Title -> the title -> START (resume that save) -> a job start. Every load: transition queued -> load begin -> load end
# -> first 3D frame. Owner's settings: 2560 x 1440, 100 %, MSAA 2x, thin outlines, modern filters, motion blur off,
# Reimagined, lighting and textures enhanced, 165 fps; warm texture cache (a copy of -Seed). Timing run: take
# C:\Users\tanih\Projects\sly2-worktrees\gpu-measure.lock first. Leaves only the summary (and -KeepLog's log).
param([string]$Exe = '', [string]$Tag = 'lt', [string]$Intro = 'skip', [switch]$NoTravel, [string]$Seed = '',
      [int]$Seconds = 240, [switch]$KeepLog, [string]$Extra = '', [switch]$JobOnly, [switch]$Retry, [switch]$Play)
$wt = Split-Path $PSScriptRoot -Parent
$main = 'C:\Users\tanih\Projects\sly2-decomp'
$py = Join-Path $main '.venv\Scripts\python.exe'
if (-not $Exe) { $Exe = Join-Path $wt 'build\rel\sly2.exe' }
if (-not $Seed) { $Seed = Join-Path $wt 'build\prebuild\texcache_warm' }
$d = Join-Path $wt "build\loadtimes\$Tag"
Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $d | Out-Null
$card = Join-Path $d 'card'
Push-Location $wt
if ($Retry) { $made = & $py scripts\warp.py make --episode 1 --job m1_neela --direct --card $card }   # (-Retry: Neyla's chase, failed by standing still -> X)
else { & $py scripts\warp.py make --episode 2 --job m2_boardroom_brawl --card $card | Out-Null }
Pop-Location
$ini = "[display]`r`nmode = fullscreen`r`naspect = 16:9`r`nframe_rate = 165`r`n[graphics]`r`npreset = custom`r`nlook = reimagined`r`n" +
       "render_scale = 100%`r`nmsaa = 2x`r`noutlines = thin`r`nfilters = modern`r`nmotion_blur = off`r`nlighting = enhanced`r`n" +
       "textures = enhanced`r`n[game]`r`nintro = $Intro`r`n"
[IO.File]::WriteAllText((Join-Path $d 'sly2.ini'), $ini)
if (Test-Path $Seed) { robocopy $Seed (Join-Path $d 'textures') /E /NFL /NDL /NJH /NJS /NP | Out-Null }
$exeName = "sly2_fastload_$Tag.exe"
Copy-Item $Exe (Join-Path $d $exeName) -Force
$tasks = Join-Path $d 'tasks.txt'; Set-Content -Path $tasks -Value '' -Encoding ascii
$pokes = Join-Path $d 'pokes.txt'; Set-Content -Path $pokes -Value '' -Encoding ascii
$iso = Get-ChildItem (Join-Path $main 'orig\disc') -Filter *.iso | Select-Object -First 1
$set = [ordered]@{ PS2_USER_DIR = $d; PS2_MEMCARD_DIR = $card; PS2_HEADLESS = '1'; PS2_AUDIO_NULL = '1'; PS2_ISO = $iso.FullName;
    PS2_LOAD_LOG = '1'; PS2_AI_POPLOG = '1'; PS2_GS_PRESENT_SIZE = '2560x1440'; PS2_WATCHDOG = "$Seconds";
    PS2_AI_WEIGHTS = (Join-Path $wt 'build\models\x4plus.bin'); PS2_INPUT = '@187D80/1DD96C+30:start:10';
    PS2_TASK_FILE = $tasks; PS2_POKE_FILE = $pokes; PS2_DUMP_FRAMES = $null; PS2_INTRO = $null; PS2_WARP_TASK = $null;
    PS2_INPUT_FILE = (Join-Path $d 'input.txt') }
Set-Content -Path (Join-Path $d 'input.txt') -Value '' -Encoding ascii
if ($Retry) { $set.PS2_WARP_TASK = ($made | Select-String 'PS2_WARP_TASK=(\S+)').Matches[0].Groups[1].Value }
foreach ($e in ($Extra -split ';' | Where-Object { $_ })) { $a, $b = $e -split '=', 2; $set[$a.Trim()] = $b }
$saved = @{}
foreach ($k in $set.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $set[$k]) }
$log = Join-Path $d 'run.log'
$p = Start-Process -FilePath (Join-Path $d $exeName) -ArgumentList (Join-Path $main 'orig\SCUS_973.16') -RedirectStandardError $log `
    -RedirectStandardOutput (Join-Path $d 'run.out') -PassThru -NoNewWindow
foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
function Read-Log { if (Test-Path $log) { [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite') | ForEach-Object { $r = New-Object IO.StreamReader($_); $t = $r.ReadToEnd(); $r.Close(); $t } } else { '' } }
# wait until the log written after character $from matches $rx, at most $s seconds; returns the log's length then (or -1)
function Wait-Log([string]$rx, [int]$from, [int]$s) {
    for ($k = 0; $k -lt $s * 4; $k++) {
        if ($p.HasExited) { return -1 }
        $t = Read-Log
        if ($t.Length -gt $from -and [regex]::IsMatch($t.Substring($from), $rx)) { return $t.Length }
        Start-Sleep -Milliseconds 250
    }
    return -1
}
# a load: wait for its end in world $wid, then the first 3D frame after it
function Wait-Load([string]$wid, [int]$from) {
    $a = Wait-Log "load end \(wid $wid\)" $from 60
    if ($a -lt 0) { return -1 }
    $t = Read-Log
    $m = [regex]::Match($t.Substring($from), "load end \(wid $wid\)")
    $e = $from + $m.Index
    $b = Wait-Log '3D on' $e 30
    if ($b -lt 0) { return $a }
    return $b
}
# (the title's START: if it started nothing within 10 s - seen in unlocked runs on a saturated machine - once more)
$again = 0
if ((Wait-Log 'title screen up' 0 120) -ge 0 -and (Wait-Log 'from 165FE4' 0 10) -lt 0 -and -not $p.HasExited) {
    Add-Content -Path (Join-Path $d 'input.txt') -Value '+0:start:10' -Encoding ascii; $again = 1
}
if ($Retry) {                                     # (title -> the job (direct) -> Job Failed -> X: the retry)
    $pos = Wait-Load '[1-9]\d*' 0                  # (the hub, then the game starts the job: 0x165710)
    if ($pos -ge 0 -and (Wait-Log 'from 165710' 0 60) -ge 0) { $t = Read-Log; $pos = Wait-Load '[1-9]\d*' ($t.LastIndexOf('from 165710')) }
    if ($pos -lt 0) { $NoTravel = $true; $k = 99 }
    for ($k = 0; $pos -ge 0 -and $k -lt 60 -and -not $p.HasExited; $k++) {
        Start-Sleep -Seconds 2
        $t = Read-Log
        if ([regex]::Matches($t.Substring($pos), 'load end \(wid').Count -ge 1 -and [regex]::IsMatch($t.Substring($pos), '3D on')) { Start-Sleep -Seconds 4; break }
        if ($k -ge 10) { Add-Content -Path (Join-Path $d 'input.txt') -Value '+0:cross:8' -Encoding ascii }
    }
    $NoTravel = $true
}
elseif ($Play) {                                  # (-Play: save and quit to the title, resume that save, start a job)
    $in = Join-Path $d 'input.txt'
    $pos = Wait-Load '8' 0
    Start-Sleep -Seconds 8
    $pos = (Read-Log).Length
    foreach ($tok in '+0:start:6', '+0:down:6', '+0:cross:6', '+0:up:6', '+0:cross:6') { Add-Content -Path $in -Value $tok -Encoding ascii; Start-Sleep -Milliseconds 1500 }
    if ((Wait-Log 'title screen up' $pos 60) -ge 0) {
        Start-Sleep -Seconds 2
        $pos = (Read-Log).Length
        Add-Content -Path $in -Value '+0:start:10' -Encoding ascii
        [void](Wait-Load '8' $pos)
        Start-Sleep -Seconds 4
        $pos = (Read-Log).Length
        Add-Content -Path $tasks -Value 'j1588:10' -Encoding ascii
        [void](Wait-Load '10' $pos)
        Start-Sleep -Seconds 4
    }
    $NoTravel = $true
}
else { $pos = Wait-Load '8' 0 }                     # (title -> hub)
if ($pos -ge 0 -and -not $NoTravel) {
    Start-Sleep -Seconds 6
    $pos = (Read-Log).Length
    Add-Content -Path $tasks -Value 'j1588:10' -Encoding ascii              # hub -> job (m2_boardroom_brawl)
    [void](Wait-Load '10' $pos)
    Start-Sleep -Seconds 8
    if ($JobOnly) { Stop-Process -Id $p.Id -Force; Start-Sleep -Seconds 1 }   # (-JobOnly: frames of the job's load with PS2_DUMP_RING)
    $pos = (Read-Log).Length
    Add-Content -Path $tasks -Value 'w8' -Encoding ascii                    # job -> hub
    [void](Wait-Load '8' $pos)
    Start-Sleep -Seconds 6
    $pos = (Read-Log).Length
    Add-Content -Path $tasks -Value 'w2' -Encoding ascii                    # level change: ep1 hub
    [void](Wait-Load '2' $pos)
    Start-Sleep -Seconds 3
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; Start-Sleep -Seconds 1 }
$lines = (Read-Log) -split "`r?`n"
$tick0 = 0
foreach ($l in $lines) { if ($l -match 'tick0 (\d+)') { $tick0 = [double]$Matches[1]; break } }
# events in time order
$ev = New-Object System.Collections.Generic.List[object]
foreach ($l in $lines) {
    if ($l -match '^\[load\] t ([\d.]+) v\d+ (.*)$') { $ev.Add([pscustomobject]@{ t = [double]$Matches[1]; e = $Matches[2] }) }
    elseif ($l -match 'ai-pop: frame \d+ v\d+ t (\d+) ms world (\d+): first 3D frame') { $ev.Add([pscustomobject]@{ t = ([double]$Matches[1] - $tick0) / 1000.0; e = "first 3D frame (wid $($Matches[2]))" }) }
    elseif ($l -match '^\[intro\] (.*)$') { $ev.Add([pscustomobject]@{ t = -1; e = "intro: $($Matches[1])" }) }
}
"load times $Tag (intro $Intro, exe $Exe)"
$title = $ev | Where-Object { $_.e -match 'title screen up' } | Select-Object -First 1
if ($title) { "  boot -> title screen: {0:N2} s" -f $title.t }
$q = $null; $b = $null; $en = $null
foreach ($x in ($ev | Where-Object { $_.t -ge 0 } | Sort-Object t)) {
    if ($x.e -match '^transition queued: desc (\w+) warp (\w+) flags (\w+) wipe (-?\d+) \(from (\w+)\)') { $q = $x; $b = $null; $en = $null; continue }
    if ($x.e -match '^load begin' -and $q) { $b = $x; continue }
    if ($x.e -match '^load end \(wid (\d+)\): ([\d.]+) s, EE thread CPU ([\d.]+) s, disc \d+ sectors \(([\d.]+) MB\)' -and $q) { $en = $x; $w = $Matches[1]; $lt = $Matches[2]; $cpu = $Matches[3]; $mb = $Matches[4]; continue }
    if ($x.e -match '^3D on' -and $q -and $en) {
        "  {0,-34} queued {1,7:N2} s -> load begin +{2:N2} -> load end +{3:N2} (load {4} s, EE CPU {5} s, {6} MB) -> first 3D frame +{7:N2} s" -f `
            ($q.e -replace '^transition queued: ', '' -replace ' warp \w+', '' -replace 'flags', 'f'), $q.t, ($b.t - $q.t), ($en.t - $q.t), $lt, $cpu, $mb, ($x.t - $q.t)
        $q = $null
    }
}
$ev | Where-Object { $_.e -match '^intro:' } | ForEach-Object { "  $($_.e)" }
if ($again) { "  (the title's first START started nothing: pressed again)" }
$lines | Where-Object { $_ -match '\[ps2\] crash|device lost|\[warp\] (task|travel)|\[poke\]' } | Select-Object -First 8 | ForEach-Object { "  $_" }
if ($KeepLog) { Copy-Item $log (Join-Path $wt "build\loadtimes\$Tag.log") -Force }
Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue
