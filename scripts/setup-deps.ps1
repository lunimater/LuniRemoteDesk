# Downloads a prebuilt FFmpeg (shared, GPL, with NVENC / AMF / QSV / libopus)
# from BtbN/FFmpeg-Builds into third_party/ffmpeg.
$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$root = Split-Path -Parent $PSScriptRoot
$dest = Join-Path $root 'third_party\ffmpeg'
if (Test-Path (Join-Path $dest 'include\libavcodec\avcodec.h')) {
    Write-Host "FFmpeg already present in $dest"
    exit 0
}

Write-Host 'Looking up the latest FFmpeg build...'
$rel = Invoke-RestMethod -Uri 'https://api.github.com/repos/BtbN/FFmpeg-Builds/releases/latest' `
    -Headers @{ 'User-Agent' = 'luniremotedesk-setup' }

# Prefer the 7.1 release branch (the API LuniRemoteDesk was written against),
# then any other release branch, then master.
$patterns = @(
    '^ffmpeg-n7\.1.*-win64-lgpl-shared-7\.1\.zip$',
    '^ffmpeg-n\d+\.\d+.*-win64-lgpl-shared-\d+\.\d+\.zip$',
    '^ffmpeg-master-latest-win64-lgpl-shared\.zip$'
)
$asset = $null
foreach ($p in $patterns) {
    $asset = $rel.assets | Where-Object { $_.name -match $p } | Sort-Object name -Descending | Select-Object -First 1
    if ($asset) { break }
}
if (-not $asset) { throw 'No win64-lgpl-shared FFmpeg build found in the latest BtbN release.' }

$tmp = Join-Path ([IO.Path]::GetTempPath()) ("luniremotedesk-ffmpeg-" + [Guid]::NewGuid())
New-Item -ItemType Directory -Path $tmp | Out-Null
$zip = Join-Path $tmp $asset.name
Write-Host "Downloading $($asset.name) ($([math]::Round($asset.size / 1MB)) MB)..."
Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip -UseBasicParsing

Write-Host 'Extracting...'
Expand-Archive -Path $zip -DestinationPath $tmp
$inner = Get-ChildItem -Path $tmp -Directory | Select-Object -First 1
New-Item -ItemType Directory -Force -Path (Split-Path $dest) | Out-Null
if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
Move-Item -Path $inner.FullName -Destination $dest
Remove-Item -Recurse -Force $tmp
Write-Host "FFmpeg ready in $dest"
