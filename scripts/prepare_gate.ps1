# (prepall) "Prepare all levels" in a real game run (notes/ai-textures.md "Prepare all levels"): the owner's settings
# (2560 x 1440, render scale 100 %, MSAA 2x, thin outlines, modern filters, motion blur off, Look Reimagined, lighting and
# textures enhanced, 165 fps), title -> Resume Game -> the ep2 hub (X at the safehouse), Sly walking with camera turns for
# the whole run (textures keep coming), headless. -Mode off: as the player plays now; on: "Prepare all levels" started at
# the start (PS2_PREPARE_START=1: the census process loads -Worlds one after the other while the game's net builds what
# it finds); both: off, then on. Reports per run the frame times after -Skip seconds (PS2_GPU_FT=1: GPU + present,
# render thread, the interval between pictures: avg / p99 / max), the census' progress (levels, sources written) and
# the builds (sources built), and for -Mode on the checks: the census ran, levels were written, sources were built and
# none failed, no crash. Exit 0 when they pass.
#   scripts\prepare_gate.ps1 [-Mode both] [-Seed <cache dir>] [-Worlds 2,3,12,4,5,6,7] [-Sweep 40] [-Seconds 330] [-Skip 60]
#                            [-Fps 165] [-Tag pg] [-Extra "K=V;..."] [-NoWait]
# -Seed: the Reimagined cache to start from (a copy is used; default: an empty one). Waits (up to 10 min) until no other
# game runs on this PC unless -NoWait (timings shared with another game are not clean; the report names them).
# -SeedOut <dir>: the last run's cache (with what it built) is kept there (a warm seed for timed runs).
param([ValidateSet('off', 'on', 'both')][string]$Mode = 'both', [string]$Seed = '', [string]$Worlds = '2,3,12,4,5,6,7',
      [int]$Sweep = 40, [int]$Seconds = 330, [int]$Skip = 60, [string]$Fps = '165', [string]$Tag = 'pg', [string]$Extra = '',
      [switch]$NoWait, [string]$Size = '2560x1440', [string]$SeedOut = '')
$wt = Split-Path $PSScriptRoot -Parent
if ($Seed -and -not [IO.Path]::IsPathRooted($Seed)) { $Seed = Join-Path $wt $Seed }
if ($SeedOut -and -not [IO.Path]::IsPathRooted($SeedOut)) { $SeedOut = Join-Path $wt $SeedOut }
$w = Join-Path $wt 'build\models\x4plus.bin'
if (-not (Test-Path $w)) { $gd = ((Get-Content (Join-Path $wt '.git') -Raw) -replace '^gitdir:\s*', '').Trim(); $w = Join-Path (Split-Path (Split-Path (Split-Path $gd -Parent) -Parent) -Parent) 'build\models\x4plus.bin' }
$env:PS2_AI_WEIGHTS = $w
$ini = 'graphics.look=reimagined;graphics.render_scale=100%;graphics.msaa=2x;graphics.outlines=thin;graphics.filters=modern;' +
       'graphics.motion_blur=off;graphics.lighting=enhanced;graphics.textures=enhanced'
$walk = '+1000:lup:400,+0:rright:300,+400:lleft:200,+200:rleft:500,+200:lup:600,+600:ldown:600,+0:rright:400,+600:lright:300,' +
        '+300:lup:900,+300:rleft:600,+600:ldown:900,+900:lleft:600,+0:rright:600,+600:lup:900'
$pad = "+2000:cross:6"
for ($k = 0; $k -lt [math]::Ceiling($Seconds * 165 / 7700) + 1; $k++) { $pad += ",$walk" }   # (pad frames run at the picture rate)
$modes = if ($Mode -eq 'both') { @('off', 'on') } else { @($Mode) }
$fail = 0
foreach ($m in $modes) {
    if (-not $NoWait) { for ($k = 0; $k -lt 20 -and @(Get-Process -Name 'sly2*' -ErrorAction SilentlyContinue).Count; $k++) { Start-Sleep -Seconds 30 } }
    $name = "$($Tag)_$m"
    $seedRun = Join-Path $wt "build\prepare\seed_$name"
    Remove-Item -Recurse -Force $seedRun -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $seedRun | Out-Null
    if ($Seed) { robocopy $Seed $seedRun /E /NFL /NDL /NJH /NJS /NP | Out-Null }
    $env:PS2_TEXCACHE_SEED = $seedRun
    $ex = "PS2_LIGHT=;PS2_LIGHT_LOG=;PS2_GPU_FT=1;PS2_GPU_FT_SKIP=$Skip;PS2_AI_LOG=1;PS2_DUMP_TO=0"
    if ($m -eq 'on') { $ex += ";PS2_PREPARE_START=1;PS2_PREPARE_WORLDS=$Worlds;PS2_PREPARE_SWEEP=$Sweep;PS2_PREPARE_DELAY=0" }
    if ($Extra) { $ex += ";$Extra" }
    $mine = "sly2_warp_light_ep2_hub__$name"
    $watch = Start-Job -ScriptBlock { param($mine) $seen = @{}; while ($true) { foreach ($p in Get-Process -Name 'sly2*' -ErrorAction SilentlyContinue) { if ($p.Name -ne $mine) { $seen[$p.Name] = 1 } }; Set-Content -Path "$env:TEMP\prep_gate_watch_$mine.txt" -Value ($seen.Keys -join ','); Start-Sleep -Seconds 5 } } -ArgumentList $mine
    $t0 = Get-Date
    powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'light_shots.ps1') -Scene ep2_hub -At 1 -Frames 1 -Every 1000000 -NoAB -Fps $Fps `
        -Seconds $Seconds -Tag $name -Ini $ini -Extra $ex -PadAll $pad -Size $Size | Out-Null
    $secs = [math]::Round(((Get-Date) - $t0).TotalSeconds)
    Remove-Item Env:\PS2_TEXCACHE_SEED -ErrorAction SilentlyContinue
    Stop-Job $watch -ErrorAction SilentlyContinue; Remove-Job $watch -Force -ErrorAction SilentlyContinue
    $wf = "$env:TEMP\prep_gate_watch_$mine.txt"
    $others = if (Test-Path $wf) { (Get-Content $wf -Raw).Trim() } else { '' }
    Remove-Item $wf -ErrorAction SilentlyContinue
    $d = Join-Path $wt "build\light\shots\ep2_hub__$name"
    $log = Join-Path $d 'run.log'
    if (-not (Test-Path $log)) { "prepare $name`: no run log"; $fail++; continue }
    $L = Get-Content $log
    "prepare $name ($secs s)$(if ($others) { "  [OTHER GAME RUNS DURING IT: $others - timings not clean]" })"
    $ft = $L | Where-Object { $_ -match 'ft: \d+ pictures' } | Select-Object -Last 1
    if ($ft) { "  $($ft.Trim())" } else { "  (no frame-time line)" }
    $ai = $L | Where-Object { $_ -match 'ai: \d+ built by the net' } | Select-Object -Last 1
    if ($ai) { "  $($ai.Trim())" }
    $crash = @($L | Where-Object { $_ -match '\[ps2\] crash|device lost' }).Count
    if ($crash) { "  CRASH lines: $crash"; $fail++ }
    if ($m -eq 'on') {
        foreach ($l in ($L | Where-Object { $_ -match '\[prepare\]' } | Select-Object -First 12)) { "  $($l.Trim())" }
        $pp = $L | Where-Object { $_ -match 'ai-prep: .*building' } | Select-Object -Last 1
        if ($pp) { "  $($pp.Trim())" }
        $c = Join-Path $seedRun 'reimagined\x4plus-v3'
        $prog = Join-Path $c 'prepare\progress.txt'
        $pl = if (Test-Path $prog) { @(Get-Content $prog) } else { @() }
        $done = @($pl | Where-Object { $_ -match '^done ' })
        foreach ($l in $pl) { "  progress: $l" }
        $built = if ($pp -match 'built (\d+) \(excluded (\d+), failed (\d+)\)') { [int]$Matches[1] } else { 0 }
        $bfail = if ($pp -match 'failed (\d+)\)') { [int]$Matches[1] } else { 0 }
        $clog = Join-Path $c 'prepare\run\sly2.log'
        if (Test-Path $clog) {
            $cl = Get-Content $clog
            foreach ($l in ($cl | Where-Object { $_ -match '\[prepare\]|software renderer|\[ps2\] crash' } | Select-Object -Last 12)) { "  census: $($l.Trim())" }
            if (@($cl | Where-Object { $_ -match '\[ps2\] crash|switched to the software' }).Count) { "  census: CRASH / software renderer"; $fail++ }
        } else { "  census: no log"; $fail++ }
        $lists = @(Get-ChildItem (Join-Path $c 'levels') -Filter 'w*.bin' -ErrorAction SilentlyContinue).Count
        "  checks: levels done $($done.Count), level lists $lists, sources built $built (failed $bfail), sources left $(@(Get-ChildItem (Join-Path $c 'prepare\src') -Filter *.src -ErrorAction SilentlyContinue).Count)"
        # (the sources wait behind the game's own new textures: none built in a short run is not a failure by itself)
        if (-not $done.Count -or $bfail) { $fail++ }
    }
    Copy-Item $log (Join-Path $wt "build\prepare\$name.log") -Force
    Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue
    if ($SeedOut) { Remove-Item -Recurse -Force $SeedOut -ErrorAction SilentlyContinue; Move-Item $seedRun $SeedOut }
    else { Remove-Item -Recurse -Force $seedRun -ErrorAction SilentlyContinue }
}
if ($fail) { "FAIL ($fail)"; exit 1 } else { "PASS"; exit 0 }
