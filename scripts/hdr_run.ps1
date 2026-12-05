# (hdr) One headless game run for the HDR checks (notes/hdr.md): the owner's settings (2560 x 1440, 100 %, MSAA 2x, thin
# outlines, modern filters, motion blur off, Look Reimagined, lighting / textures enhanced), a warp into a hub, extra
# environment, the run folder under build\hdr\<name> (its own PS2_USER_DIR: never %LOCALAPPDATA%\Sly2).
#   .\scripts\hdr_run.ps1 -Name t1 [-Episode 1] [-Seconds 90] [-Look reimagined] [-Blur off] [-Fps 60] [-Extra "K=V;K=V"]
#                        [-Pad "+2000:cross:6,..."] [-Release] [-Window]
# Prints the run folder; the caller reads run.log / dumps and deletes the folder.
param([Parameter(Mandatory = $true)][string]$Name, [int]$Episode = 1, [int]$Seconds = 90, [string]$Look = 'reimagined',
      [string]$Blur = 'off', [string]$Fps = '60', [string]$Extra = '', [string]$Pad = '', [switch]$Release, [switch]$Window,
      [string]$Size = '2560x1440', [string]$Ini = '', [int]$DumpEvery = 100000)
$root = Split-Path $PSScriptRoot -Parent
$free = [math]::Round((Get-PSDrive C).Free / 1GB, 1)
if ($free -lt 40) { "C: has $free GB free (< 40): not starting"; exit 2 }
$runName = "hdr_$Name"
$w = Join-Path $root "build\warp\$runName"
Remove-Item -Recurse -Force $w -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $w | Out-Null
$ini = "[display]`r`naspect = 16:9`r`nframe_rate = $Fps`r`n$Ini`r`n[graphics]`r`npreset = custom`r`nlook = $Look`r`nrender_scale = 100%`r`nmsaa = 2x`r`n" +
       "outlines = thin`r`nfilters = modern`r`nmotion_blur = $Blur`r`nlighting = enhanced`r`ntextures = enhanced`r`n"
[IO.File]::WriteAllText((Join-Path $w 'sly2.ini'), $ini)
$set = [ordered]@{ PS2_GS_PRESENT_SIZE = $Size; PS2_GS_GOVERNOR = '0'; PS2_R2 = $null; PS2_GS_SCALE = $null; PS2_MFT = $null;
                   PS2_LIGHT = $null; PS2_USER_DIR = $w }
$wm = Join-Path $root 'build\models\x4plus.bin'
if (Test-Path $wm) { $set.PS2_AI_WEIGHTS = $wm }
foreach ($e in ($Extra -split ';' | Where-Object { $_ })) { $a, $b = $e -split '=', 2; $set[$a.Trim()] = $b }
$saved = @{}
foreach ($k in $set.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $set[$k]) }
$wa = @('-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'warp_run.ps1'), '-Episode', "$Episode", '-Seconds', "$Seconds",
        '-DumpEvery', "$DumpEvery", '-Name', $runName, '-Play')
if ($Release) { $wa += '-Release' }
if ($Window) { $wa += '-Window' }
if ($Pad) { $wa += @('-Pad', $Pad) }
& powershell @wa | Out-Null
foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
Remove-Item (Join-Path $w 'sly2_warp_*.exe') -ErrorAction SilentlyContinue
$w
