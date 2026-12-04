# (hudhd) Pictures of the 2D layer (HUD, pause menu, title) at 2560 x 1440 with the owner's settings, headless: the release
# build at a warp scenario (scripts\warp_run.ps1), VBlanks At, At + Every, ... (Count pictures) dumped as PNGs into
# build\hudshots\<Name>\. Settings: -Ini "section.key=value;..." over the owner's set (-Look faithful|retro|reimagined).
#   .\scripts\hud_shots.ps1 -Name hud_ep3 -Episode 3 -Play -At 5000 -Pad "+2600:l3:10" [-Env "PS2_HUDHD=0"] [-Exe x.exe]
#   .\scripts\hud_shots.ps1 -Name title -Episode 1 -TitleFrame 99999 -At 2900
# Delete build\hudshots\<Name> when done (11 MB per picture).
param([Parameter(Mandatory = $true)][string]$Name, [int]$Episode = 3, [string]$Job = "", [switch]$Direct, [switch]$Play,
      [int]$At = 5000, [int]$Count = 6, [int]$Every = 20, [string]$Pad = "", [string]$Ini = "", [string]$Env = "",
      [string]$Exe = "", [int]$TitleFrame = 0, [string]$Look = "faithful", [int]$Seconds = 0)
$root = Split-Path $PSScriptRoot -Parent
$free = [math]::Round((Get-PSDrive C).Free / 1GB, 1)
if ($free -lt 40) { "C: has $free GB free (< 40): not starting"; exit 2 }
$owner = "graphics.preset=custom;graphics.look=$Look;graphics.renderer_mode=modern;graphics.render_scale=100%;graphics.msaa=2x;" +
         "graphics.outlines=thin;graphics.filters=modern;graphics.motion_blur=off;graphics.lighting=enhanced;graphics.textures=enhanced;" +
         "display.aspect=16:9"
$sec = [ordered]@{}
foreach ($kv in (($owner + ';' + $Ini) -split ';' | Where-Object { $_ })) {
    $k, $v = $kv -split '=', 2; $s, $key = $k.Trim() -split '\.', 2
    if (-not $sec.Contains($s)) { $sec[$s] = [ordered]@{} }
    $sec[$s][$key] = $v.Trim()
}
$w = Join-Path $root "build\warp\hs_$Name"
New-Item -ItemType Directory -Force $w | Out-Null
$txt = ($sec.Keys | ForEach-Object { $s = $_; "[$s]"; $sec[$s].Keys | ForEach-Object { "$_ = $($sec[$s][$_])" } }) -join "`r`n"
[IO.File]::WriteAllText((Join-Path $w 'sly2.ini'), $txt + "`r`n")
$set = @{ PS2_GS_PRESENT_SIZE = '2560x1440'; PS2_DUMP_FROM = "$At"; PS2_DUMP_TO = "$($At + $Count * $Every - 1)" }
foreach ($kv in ($Env -split ';' | Where-Object { $_ })) { $k, $v = $kv -split '=', 2; $set[$k.Trim()] = $v }
$saved = @{}
foreach ($k in $set.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $set[$k]) }
if ($Exe) { $env:M9_GAME_EXE = $Exe }
$wa = @('-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'warp_run.ps1'), '-Episode', "$Episode", '-Release',
        '-Seconds', "$(if ($Seconds) { $Seconds } else { [int](($At + $Count * $Every) / 60 * 2) + 30 })", '-DumpEvery', "$Every", '-Name', "hs_$Name")
if ($Job) { $wa += @('-Job', $Job) }
if ($Direct) { $wa += '-Direct' }
if ($Play) { $wa += '-Play' }
if ($Pad) { $wa += @('-Pad', $Pad) }
if ($TitleFrame) { $wa += @('-TitleFrame', "$TitleFrame") }
& powershell @wa | Out-Null
foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
Remove-Item Env:\M9_GAME_EXE -ErrorAction SilentlyContinue
Remove-Item (Join-Path $w 'sly2_warp_*.exe') -ErrorAction SilentlyContinue
$out = Join-Path $root "build\hudshots\$Name"
New-Item -ItemType Directory -Force $out | Out-Null
Remove-Item (Join-Path $out '*') -ErrorAction SilentlyContinue
Get-ChildItem (Join-Path $w 'frames') -Filter 'frame_*.png' -ErrorAction SilentlyContinue | Move-Item -Destination $out -Force
Copy-Item (Join-Path $w 'run.log') (Join-Path $out 'run.log') -ErrorAction SilentlyContinue
Get-ChildItem $out -Filter '*.png' | ForEach-Object { $_.FullName }
