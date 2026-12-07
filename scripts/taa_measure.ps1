# (upscale) TAA measurements on the owner's settings (notes/taa.md "Measuring"): the reim stability gate's deterministic
# paths (START anchored at the title, one X at the safehouse, the pad and the dump window relative to it, the game clock
# stepped 1/120 s a frame: the same pictures every run), every picture dumped (BMP, 2560 x 1440).
#   -Mode ab    one run, TAA alternating with the in-run A/B (PS2_GPU_AB=<Phase> PS2_GPU_AB_R8=131072: off in A phases, on
#               in B); the first -Skip pictures after each switch left out (the history's warm-up / the other mode's);
#               flicker per motion of each set with build\stability_check.exe at 8 x 8 blocks (thresholds 3 and 12) and
#               2 x 2 blocks (edge shimmer: pixel-scale crawl). Dumps deleted unless -Keep.
#   -Mode dump  one run as configured (no A/B), the pictures kept in build\taa\<Tag> for scripts\taa_compare.c.
#   -Mode cost  no dumps, the in-run A/B every -Phase pictures (default 120 here) at -Fps (165): the GPU time per picture
#               of each phase ("ab-gpu", "ab-worst" lines; A TAA off, B on - -Mask another R8P bit). Needs the GPU lock.
#   -Shot orbit (ep1 hub: Sly runs, the camera orbits) | trees (ep2 hub: past a torch into the trees' shadows)
#   -Ini "section.key=value;..." over the owner's set; -Extra "ENV=value;..."
param([ValidateSet('ab', 'dump', 'cost')][string]$Mode = 'ab', [ValidateSet('orbit', 'trees')][string]$Shot = 'orbit', [int]$Frames = 300,
      [int]$Phase = 24, [int]$Skip = 8, [string]$Tag = '', [string]$Ini = '', [string]$Extra = '', [switch]$Keep, [string]$Exe = '', [int]$Seconds = 0, [switch]$NoAi, [string]$Fps = '120', [int]$Mask = 131072)
$wt = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'project.ps1')
$chk = Join-Path $wt 'build\stability_check.exe'
if (-not (Test-Path $chk) -or (Get-Item $chk).LastWriteTime -lt (Get-Item (Join-Path $PSScriptRoot 'stability_check.c')).LastWriteTime) {
    & $ProjectClang -O2 -o $chk (Join-Path $PSScriptRoot 'stability_check.c')
}
$free = (Get-PSDrive C).Free / 1GB
if ($free -lt 60) { "C: has $([math]::Round($free)) GB free (< 60): not starting"; exit 2 }
if (-not $Tag) { $Tag = "taa_$Mode`_$Shot" }
$w = Join-Path $wt 'build\models\x4plus.bin'
if (Test-Path $w) { $env:PS2_AI_WEIGHTS = $w }
if (-not $env:PS2_TEXCACHE_SEED) { $env:PS2_TEXCACHE_SEED = Join-Path $wt 'build\reimagine\texcache' }
if ($NoAi) {   # (picture comparisons between runs: no AI textures at all - Faithful's, the same in every run)
    $env:PS2_AI_WEIGHTS = Join-Path $wt 'build\models\none.bin'
    $env:PS2_TEXCACHE_SEED = Join-Path $wt "build\reimagine\texcache_none_$Tag"
    Remove-Item -Recurse -Force $env:PS2_TEXCACHE_SEED -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $env:PS2_TEXCACHE_SEED | Out-Null
}
$owner = "graphics.look=reimagined;graphics.render_scale=100%;graphics.msaa=2x;graphics.outlines=thin;graphics.filters=modern;" +
         "graphics.motion_blur=off;graphics.lighting=enhanced;graphics.textures=enhanced;graphics.preset=custom"
if ($Ini) { $owner += ";$Ini" }
if ($Mode -eq 'cost') { if ($Phase -eq 24) { $Phase = 120 }; if ($Fps -eq '120') { $Fps = '165' } }
if ($Mode -eq 'cost' -and $Shot -eq 'orbit') { $scene = 'ep1_hub'; $pad = '+2000:cross:6,+1000:lup:9000,+0:rright:9000' }
elseif ($Mode -eq 'cost') { $scene = 'ep2_hub'; $pad = '+2000:cross:6,+1000:lup:400,+0:lleft:200,+400:lup:9000,+0:rleft:9000' }
elseif ($Shot -eq 'orbit') { $scene = 'ep1_hub'; $pad = "+2000:cross:6,+1000:lup:1500,+0:rright:1500,+300:dump:$Frames" }
else { $scene = 'ep2_hub'; $pad = "+2000:cross:6,+1000:lup:400,+0:lleft:200,+50:dump:$Frames,+350:lup:600" }
$ex = if ($Mode -eq 'cost') { "PS2_LIGHT=;PS2_LIGHT_LOG=;PS2_DUMP_FROM=99999999;PS2_DUMP_TO=0;PS2_TAA_LOG=1;PS2_GPU_AB_R8=$Mask" } else { "PS2_LIGHT=;PS2_LIGHT_LOG=;PS2_DUMP_BMP=1;PS2_DUMP_WAIT=1;PS2_TEX_SWAPLOG=1;PS2_DUMP_FROM=script;PS2_DUMP_TO=0;PS2_FRAME_DT_FIXED=1;PS2_TAA_LOG=1;PS2_REIM_LOG=1" }
if ($Mode -eq 'ab') { $ex += ";PS2_GPU_AB_R8=131072;PS2_GPU_AB_LOG=1" }
if ($Mode -ne 'dump') { $ex += ";PS2_TAA=1" }   # (TAA on: the A/B bit turns it off in A phases; -Extra may override)
if ($Extra) { $ex += ";$Extra" }
if ($Exe) { $env:M9_GAME_EXE = $Exe }
$la = @('-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'light_shots.ps1'), '-Scene', $scene, '-At', '1', '-Frames', '1',
        '-Every', '1', '-Phase', "$Phase", '-Fps', $Fps, '-Seconds', "$(if ($Seconds) { $Seconds } else { [int](240 + $Frames * 0.4) })", '-Tag', $Tag, '-Ini', $owner,
        '-Extra', $ex, '-PadAll', $pad)
if ($Mode -eq 'dump') { $la += '-NoAB' }
$watch = $null
if ($Mode -ne 'cost') {   # (the game runs until -Seconds: stop it once every picture of the window is written)
    $fr = Join-Path $wt "build\warp\light_$($scene)__$Tag\frames"
    $gexe = "sly2_warp_light_$($scene)__$Tag"
    $cmd = "`$n0 = -1; while (`$true) { Start-Sleep 10; `$n = @(Get-ChildItem '$fr' -Filter 'frame_*.bmp' -ErrorAction SilentlyContinue).Count; " +
           "if (`$n -ge $($Frames - 1) -and `$n -eq `$n0) { Start-Sleep 5; Stop-Process -Name '$gexe' -Force -ErrorAction SilentlyContinue; break }; `$n0 = `$n }"
    $watch = Start-Process powershell -ArgumentList '-NoProfile', '-Command', $cmd -WindowStyle Hidden -PassThru
}
powershell @la | Out-Null
if ($watch -and -not $watch.HasExited) { Stop-Process -Id $watch.Id -Force -ErrorAction SilentlyContinue }
Remove-Item Env:\M9_GAME_EXE -ErrorAction SilentlyContinue
$d = Join-Path $wt "build\light\shots\$($scene)__$Tag"
$n = @(Get-ChildItem $d -Filter 'frame_*.bmp' -ErrorAction SilentlyContinue).Count
"$Tag`: $n pictures"
Select-String -Path (Join-Path $d 'run.log') -Pattern 'taa:' -ErrorAction SilentlyContinue | Select-Object -Last 1 | ForEach-Object { "  $($_.Line.Trim())" }
Select-String -Path (Join-Path $d 'run.log') -Pattern 'taa-stats:' -ErrorAction SilentlyContinue | Select-Object -Last 3 | ForEach-Object { "  $($_.Line.Trim())" }
if ($Mode -eq 'cost') {
    Select-String -Path (Join-Path $d 'run.log') -Pattern 'ab-gpu|ab-worst|prof: ' | ForEach-Object { "  $($_.Line.Trim())" }
    Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue
    exit 0
}
if ($Mode -eq 'dump') {
    $out = Join-Path $wt "build\taa\$Tag"
    Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force (Split-Path $out -Parent) | Out-Null
    Move-Item $d $out
    "  kept in $out"
    exit 0
}
$ph = @(Select-String -Path (Join-Path $d 'run.log') -Pattern 'ab: phase ([AB]) from v(\d+)' | ForEach-Object { @{ p = $_.Matches[0].Groups[1].Value; v = [int]$_.Matches[0].Groups[2].Value } })
foreach ($s in 'A', 'B') { New-Item -ItemType Directory -Force (Join-Path $d $s) | Out-Null }
foreach ($f in Get-ChildItem $d -Filter 'frame_*.bmp') {
    $v = [int]($f.BaseName -replace 'frame_', '')
    $cur = $null; $start = 0
    foreach ($x in $ph) { if ($x.v -le $v) { $cur = $x.p; $start = $x.v } }
    if (-not $cur -or $v - $start -lt $Skip) { continue }
    Move-Item $f.FullName (Join-Path $d "$cur\$($f.Name)")
}
foreach ($s in 'A', 'B') {
    $c = @(Get-ChildItem (Join-Path $d $s) -Filter 'frame_*.bmp').Count
    "$Tag $s ($c pictures): 8x8 thr 3: $(& $chk (Join-Path $d $s) 3 64 - 0.12)"
    "  8x8 thr 12: $(& $chk (Join-Path $d $s) 12 64 - 0.12)"
    "  2x2 thr 6: $(& $chk (Join-Path $d $s) 6 64 - 0.12 '0,0,1,1' - 2)"
    "  2x2 thr 16: $(& $chk (Join-Path $d $s) 16 64 - 0.12 '0,0,1,1' - 2)"
    $det = Join-Path $wt 'build\taa_detail.exe'
    if (Test-Path $det) { "  detail: $(& $det (Join-Path $d $s) 0.12)" }
}
if (-not $Keep) { Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue }
