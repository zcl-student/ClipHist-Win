param(
    [string]$Exe = "",
    [switch]$SkipRun
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $root "dist\ClipHist.exe" }

$failed = 0
function Check($name, $ok, $detail = "") {
    if ($ok) {
        Write-Host ("[PASS] " + $name) -ForegroundColor Green
    } else {
        Write-Host ("[FAIL] " + $name + "  " + $detail) -ForegroundColor Red
        $script:failed++
    }
}

Write-Host "== ClipHist smoke test ==" -ForegroundColor Cyan
Write-Host ("exe: " + $Exe)

Check "exe exists" (Test-Path $Exe) $Exe
if (-not (Test-Path $Exe)) { exit 1 }

# --- PE 头 ---
$machine = 0
$magic = 0
$subsystem = 0
$fs = [System.IO.File]::OpenRead($Exe)
try {
    $br = New-Object System.IO.BinaryReader($fs)
    $fs.Position = 0x3C
    $pe = $br.ReadUInt32()
    $fs.Position = $pe
    $sig = $br.ReadBytes(4)
    Check "PE signature" ($sig[0] -eq 0x50 -and $sig[1] -eq 0x45 -and $sig[2] -eq 0 -and $sig[3] -eq 0) ([BitConverter]::ToString($sig))
    $fs.Position = $pe + 4
    $machine = $br.ReadUInt16()
    $fs.Position = $pe + 24
    $magic = $br.ReadUInt16()
    $optSubsystemOffset = if ($magic -eq 0x20B) { 68 } else { 64 }
    $fs.Position = $pe + 24 + $optSubsystemOffset
    $subsystem = $br.ReadUInt16()
} finally {
    $fs.Dispose()
}

Check "PE x64" ($machine -eq 0x8664) ("0x{0:X4}" -f $machine)
Check "PE32+" ($magic -eq 0x20B) ("0x{0:X4}" -f $magic)
Check "GUI subsystem" ($subsystem -eq 2) ("subsystem=" + $subsystem)

# --- 版本资源 ---
$vi = (Get-Item $Exe).VersionInfo
Check "FileVersion 1.0.0.0" ($vi.FileVersion -eq "1.0.0.0") ("FileVersion=" + $vi.FileVersion)
Check "ProductName set" ([bool]$vi.ProductName) ("ProductName=" + $vi.ProductName)
Check "LegalCopyright set" ([bool]$vi.LegalCopyright) ("LegalCopyright=" + $vi.LegalCopyright)

# --- 导入表：不允许网络库 ---
$objdump = $null
$candidates = @()
if ($env:MINGW_BIN) { $candidates += (Join-Path $env:MINGW_BIN "objdump.exe") }
$cmd = Get-Command objdump.exe -ErrorAction SilentlyContinue
if ($cmd) { $candidates += $cmd.Source }
$candidates += "E:\mingw64\bin\objdump.exe"
$objdump = $candidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1

if ($objdump) {
    $imports = & $objdump -p $Exe | Select-String "DLL Name:" |
        ForEach-Object { ($_.Line -split ":", 2)[1].Trim().ToLower() }
    $blocked = @("ws2_32.dll", "winhttp.dll", "wininet.dll", "urlmon.dll", "dnsapi.dll", "httpapi.dll", "mswsock.dll")
    $bad = @($imports | Where-Object { $blocked -contains $_ })
    Check "no network DLL imports" ($bad.Count -eq 0) ($bad -join ", ")
} else {
    Write-Host "[SKIP] objdump.exe not found; import check skipped" -ForegroundColor Yellow
}

# --- 可选：/dump 离屏渲染 ---
if ($SkipRun) {
    Write-Host "[SKIP] /dump runtime check (-SkipRun)" -ForegroundColor Yellow
} else {
    $running = Get-Process ClipHist -ErrorAction SilentlyContinue
    if ($running) {
        Write-Host "[SKIP] ClipHist is running; close it before running /dump" -ForegroundColor Yellow
    } elseif (-not $env:APPDATA) {
        Write-Host "[SKIP] APPDATA is empty; /dump check skipped" -ForegroundColor Yellow
    } else {
        $dump = Join-Path $env:APPDATA "ClipHist\dump.bmp"
        if (Test-Path $dump) { Remove-Item $dump -Force }
        $p = Start-Process -FilePath $Exe -ArgumentList "/dump" -PassThru -Wait
        Check "/dump exit 0" ($p.ExitCode -eq 0) ("exit=" + $p.ExitCode)
        Check "/dump writes dump.bmp" (Test-Path $dump) $dump
    }
}

Write-Host ""
if ($failed -ne 0) {
    Write-Host ("SMOKE TEST FAILED: " + $failed + " check(s)") -ForegroundColor Red
    exit 1
}
Write-Host "SMOKE TEST PASSED" -ForegroundColor Green
exit 0
