# (mips) Distant-surface shimmer A/B in ONE run (notes/enhanced-textures.md "Distant surfaces"): the deterministic camera
# paths of reim_ab_stability.ps1 (orbit: ep1 hub, the camera orbits Sly; trees: ep2 hub, a walk into the trees) on the
# owner's settings (1440p, render scale 100 %, MSAA 2x, thin outlines, filters modern, motion blur off, Reimagined,
# 120 fps for the dumps); PS2_GPU_AB=<Phase> PS2_GPU_AB_R8=1048576 (R8P_MIPS): 0.1.1359's sampling in A phases, the new
# one in B. Every picture is dumped (BMP), sorted into A / B by the logged phase switches, and measured with
# build\stability_check.exe at pixel scale (2 x 2 blocks: texture shimmer is a per-pixel reversal that 8 x 8 means hide)
# in three regions - far (the upper part under the HUD band: distant ground, roofs, walls), near (the lower 40 %: the
# ground at Sly's feet) and all - plus the detail (mean |Laplacian|: sharpness; aliasing raises it too).
#   -Look faithful: the same in Faithful.  -Shot pan (default): ep1 hub, Sly stands, the camera turns slowly (-Stick: rx value).
#   -Seconds: the run's length (a loaded GPU makes the game slow; the pictures are the same at any speed). -Extra "K=V;..": env for both.
# Dumps are deleted unless -Keep (2560 x 1440 BMPs: ~15 MB each). Needs the GPU measurement lock (the caller's job).
param([ValidateSet('orbit', 'trees', 'pan')][string]$Shot = 'pan', [string]$Stick = 'A0', [int]$Seconds = 600, [int]$Frames = 300, [int]$Phase = 6, [double]$Thr = 4,
      [string]$Tag = '', [string]$Extra = '', [string]$Look = 'reimagined', [switch]$Keep, [int]$Block = 2)
$wt = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'project.ps1')
$chk = Join-Path $wt 'build\stability_check.exe'
if (-not (Test-Path $chk) -or (Get-Item $chk).LastWriteTime -lt (Get-Item (Join-Path $PSScriptRoot 'stability_check.c')).LastWriteTime) {
    & $ProjectClang -O2 -o $chk (Join-Path $PSScriptRoot 'stability_check.c')
}
$free = (Get-PSDrive C).Free / 1GB
if ($free -lt 40) { "C: has $([math]::Round($free)) GB free (< 40): not starting"; exit 2 }
if (-not $Tag) { $Tag = "mips_$Shot`_$Look" }
$w = Join-Path $wt 'build\models\x4plus.bin'
if (Test-Path $w) { $env:PS2_AI_WEIGHTS = $w }
if (-not $env:PS2_TEXCACHE_SEED) { $env:PS2_TEXCACHE_SEED = Join-Path $wt 'build\reimagine\texcache' }
$ini = "graphics.look=$Look;graphics.render_scale=100%;graphics.msaa=2x;graphics.outlines=thin;graphics.filters=modern;" +
       "graphics.motion_blur=off;graphics.lighting=enhanced;graphics.textures=enhanced;graphics.preset=custom"
if ($Shot -eq 'orbit') { $scene = 'ep1_hub'; $pad = "+2000:cross:6,+1000:lup:1500,+0:rright:1500,+300:dump:$Frames" }
elseif ($Shot -eq 'trees') { $scene = 'ep2_hub'; $pad = "+2000:cross:6,+1000:lup:400,+0:lleft:200,+50:dump:$Frames,+350:lup:600" }
else { $scene = 'ep1_hub'; $pad = "+2000:cross:6,+1500:rx$($Stick):3000,+300:dump:$Frames" }   # (pan: Sly stands, the camera turns slowly - legitimate change is smooth at pixel scale, aliasing is not)
$ex = "PS2_LIGHT=;PS2_LIGHT_LOG=;PS2_DUMP_BMP=1;PS2_DUMP_WAIT=1;PS2_GPU_AB_R8=1048576;PS2_GPU_AB_LOG=1;PS2_TEX_SWAPLOG=1;" +
      "PS2_DUMP_FROM=script;PS2_DUMP_TO=0;PS2_FRAME_DT_FIXED=1"
if ($Extra) { $ex += ";$Extra" }
powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'light_shots.ps1') -Scene $scene -At 1 -Frames 1 -Every 1 -Phase $Phase -Fps 120 `
    -Seconds $Seconds -Tag $Tag -Ini $ini -Extra $ex -PadAll $pad | Out-Null
$d = Join-Path $wt "build\light\shots\$($scene)__$Tag"
$ph = @(Select-String -Path (Join-Path $d 'run.log') -Pattern 'ab: phase ([AB]) from v(\d+)' | ForEach-Object { @{ p = $_.Matches[0].Groups[1].Value; v = [int]$_.Matches[0].Groups[2].Value } })
foreach ($s in 'A', 'B') { New-Item -ItemType Directory -Force (Join-Path $d $s) | Out-Null }
$skip = if ($Phase -le 1) { 0 } elseif ($Phase -le 8) { 1 } else { 4 }
foreach ($f in Get-ChildItem $d -Filter 'frame_*.bmp') {
    $v = [int]($f.BaseName -replace 'frame_', '')
    $cur = $null; $start = 0
    foreach ($x in $ph) { if ($x.v -le $v) { $cur = $x.p; $start = $x.v } }
    if (-not $cur -or $v - $start -lt $skip) { continue }
    Move-Item $f.FullName (Join-Path $d "$cur\$($f.Name)")
}
$res = @{}
foreach ($reg in @(@('far', '0,0.12,1,0.5'), @('near', '0,0.6,1,1'), @('all', '0,0,1,1'))) {
    foreach ($s in 'A', 'B') {
        $r = (& $chk (Join-Path $d $s) $Thr 64 - 0.12 $reg[1] - $Block 0 detail) -join ' '
        $fl = [regex]::Match($r, 'flicker ([\d.]+) per 1000 \(all\)').Groups[1].Value
        $mo = [regex]::Match($r, 'motion ([\d.]+)').Groups[1].Value
        $ji = [regex]::Match($r, 'jitter ([\d.]+) \(all\)').Groups[1].Value
        $de = [regex]::Match($r, 'detail ([\d.]+)').Groups[1].Value
        $pi = [regex]::Match($r, 'pictures (\d+)').Groups[1].Value
        $res["$($reg[0])$s"] = @([double]$fl, [double]$mo, [double]$ji, [double]$de)
        "$Tag $($reg[0]) $s`: pictures $pi, flicker $fl per 1000, motion $mo, jitter $ji, detail $de"
    }
    $a = $res["$($reg[0])A"]; $b = $res["$($reg[0])B"]
    if ($a[0] -gt 0) { "$Tag $($reg[0]) B/A: flicker $([math]::Round($b[0] / $a[0], 3))x, jitter $([math]::Round($b[2] / [math]::Max($a[2], 1e-6), 3))x, detail $([math]::Round($b[3] / [math]::Max($a[3], 1e-6), 3))x" }
}
$sw = Select-String -Path (Join-Path $d 'run.log') -Pattern 'tex-swap: frame' | Select-Object -Last 1
if ($sw) { "$Tag swaps: $($sw.Line.Trim())" }
$tl = Select-String -Path (Join-Path $d 'run.log') -Pattern 'tex: Enhanced textures on' | Select-Object -First 1
if ($tl) { "$Tag $($tl.Line.Trim())" }
if (-not $Keep) { Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue }
