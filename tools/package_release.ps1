param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory)][string]$Version
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$projectRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$runtime = [System.IO.Path]::GetFullPath((Join-Path $BuildDirectory 'bin\Release'))
$output = [System.IO.Path]::GetFullPath($OutputDirectory)
$safeVersion = $Version -replace '[^0-9A-Za-z._-]', '-'
$packageName = "history-assistant-$safeVersion-windows-x64"
$staging = Join-Path $output $packageName
$archive = Join-Path $output "$packageName.zip"
$checksum = "$archive.sha256"

$requiredFiles = @(
    'auto_history.exe',
    'history_ui.exe',
    'onnxruntime.dll',
    'Qt5Core.dll',
    'Qt5Gui.dll',
    'Qt5Widgets.dll',
    'strategy_policy.json'
)
$worldRuntime = Join-Path $runtime 'opencv_world4100.dll'
if (Test-Path -LiteralPath $worldRuntime) {
    $requiredFiles += 'opencv_world4100.dll'
} else {
    $requiredFiles += @('opencv_core4100.dll', 'opencv_imgcodecs4100.dll', 'opencv_imgproc4100.dll')
}
foreach ($file in $requiredFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $runtime $file))) {
        throw "Release runtime is missing $file"
    }
}
foreach ($directory in @('models', 'platforms')) {
    if (-not (Test-Path -LiteralPath (Join-Path $runtime $directory))) {
        throw "Release runtime is missing $directory"
    }
}
if (Test-Path -LiteralPath (Join-Path $runtime 'rapid_ocr.dll')) {
    throw 'rapid_ocr.dll must not be packaged; RapidOCR is statically linked'
}

New-Item -ItemType Directory -Force -Path $output | Out-Null
if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive -Force }
if (Test-Path -LiteralPath $checksum) { Remove-Item -LiteralPath $checksum -Force }
New-Item -ItemType Directory -Path $staging | Out-Null

foreach ($file in $requiredFiles) {
    Copy-Item -LiteralPath (Join-Path $runtime $file) -Destination $staging
}
Copy-Item -LiteralPath (Join-Path $runtime 'models') -Destination $staging -Recurse
Copy-Item -LiteralPath (Join-Path $runtime 'platforms') -Destination $staging -Recurse
Copy-Item -LiteralPath (Join-Path $projectRoot 'docs\RELEASE_README.md') `
    -Destination (Join-Path $staging 'README.md')
Copy-Item -LiteralPath (Join-Path $projectRoot 'LICENSE') -Destination $staging
Copy-Item -LiteralPath (Join-Path $projectRoot 'THIRD_PARTY_NOTICES.md') -Destination $staging
Copy-Item -LiteralPath (Join-Path $projectRoot 'src\third_party\rapidocr\LICENSE') `
    -Destination (Join-Path $staging 'LICENSE-RapidOCR-Apache-2.0.txt')
$lineupCsv = @(Get-ChildItem -LiteralPath (Join-Path $projectRoot 'data') -File -Filter '*.csv')
if ($lineupCsv.Count -ne 1) { throw "Expected exactly one public lineup CSV, found $($lineupCsv.Count)" }
Copy-Item -LiteralPath $lineupCsv[0].FullName -Destination $staging

$manifest = [ordered]@{
    project = 'history-assistant'
    version = $Version
    platform = 'windows-x64'
    mode = 'normal'
    targetLevels = [ordered]@{
        level0 = 323
        level1 = 15116
        level2 = 366361
    }
    strategyAlgorithm = 'compatible-target-next-value-v4'
    rapidOcr = 'statically linked'
    openCv = '4.10.0'
    onnxRuntime = '1.20.1'
    commit = if ($env:GITHUB_SHA) { $env:GITHUB_SHA } else { 'uncommitted' }
}
$manifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $staging 'release-manifest.json') -Encoding UTF8

Compress-Archive -LiteralPath $staging -DestinationPath $archive -CompressionLevel Optimal
$hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $(Split-Path $archive -Leaf)" | Set-Content -LiteralPath $checksum -Encoding ASCII

if ($env:GITHUB_OUTPUT) {
    "archive=$archive" | Out-File -FilePath $env:GITHUB_OUTPUT -Encoding utf8 -Append
    "checksum=$checksum" | Out-File -FilePath $env:GITHUB_OUTPUT -Encoding utf8 -Append
}

[pscustomobject]@{
    ok = $true
    archive = $archive
    checksum = $checksum
    sha256 = $hash
} | ConvertTo-Json -Compress
