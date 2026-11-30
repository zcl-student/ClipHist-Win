param(
    [switch]$NoBuild
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

if (-not $NoBuild) {
    Write-Host "== build ==" -ForegroundColor Cyan
    $python = $env:PYTHON
    if (-not $python) {
        $cmd = Get-Command python.exe -ErrorAction SilentlyContinue
        if ($cmd) { $python = $cmd.Source }
    }
    if (-not $python) {
        $cmd = Get-Command py.exe -ErrorAction SilentlyContinue
        if ($cmd) { $python = $cmd.Source }
    }
    if (-not $python) { throw "python not found; install Python 3 or set PYTHON" }
    & $python (Join-Path $root "build.py")
    if ($LASTEXITCODE -ne 0) { throw "build.py failed with exit code $LASTEXITCODE" }
}

$rcPath = Join-Path $root "res\app.rc"
$rc = Get-Content $rcPath -Raw
$m = [regex]::Match($rc, 'FILEVERSION\s+(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)')
if (-not $m.Success) { throw "FILEVERSION not found in res\app.rc" }
$ver = "$($m.Groups[1].Value).$($m.Groups[2].Value).$($m.Groups[3].Value)"

$exe = Join-Path $root "dist\ClipHist.exe"
if (-not (Test-Path $exe)) { throw "dist\ClipHist.exe not found; run build.py first" }

$releaseDir = Join-Path $root "dist\release"
$stage = Join-Path $releaseDir "ClipHist-$ver-win64"
$zip = Join-Path $releaseDir "ClipHist-$ver-win64.zip"

if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Path $stage -Force | Out-Null

Copy-Item $exe (Join-Path $stage "ClipHist.exe") -Force
foreach ($name in @("README.md", "LICENSE", "CHANGELOG.md", "SECURITY.md")) {
    $src = Join-Path $root $name
    if (Test-Path $src) { Copy-Item $src (Join-Path $stage $name) -Force }
}
$docs = Join-Path $root "docs"
if (Test-Path $docs) { Copy-Item $docs (Join-Path $stage "docs") -Recurse -Force }

if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip -CompressionLevel Optimal

$lines = @()
Get-ChildItem $stage -File -Recurse | Sort-Object FullName | ForEach-Object {
    $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower()
    $rel = $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
    $lines += "$h  $rel"
}
$zh = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
$lines += "$zh  $(Split-Path $zip -Leaf)"
$lines | Set-Content (Join-Path $releaseDir "SHA256SUMS.txt") -Encoding ascii

Write-Host ""
Write-Host "release stage: $stage"
Write-Host "release zip  : $zip"
Write-Host "checksums    : $(Join-Path $releaseDir 'SHA256SUMS.txt')"
Write-Host ("zip sha256   : " + $zh) -ForegroundColor Cyan
