param(
    [string]$Destination = (Join-Path $PSScriptRoot '..\.deps')
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Set-StrictMode -Version Latest

$OpenCvVersion = '4.10.0'
$OnnxRuntimeVersion = '1.20.1'
$OpenCvSha256 = 'BFF38466091C313DAC21A0B73EEA8278316A89C1D434C6F0B10697E087670168'
$OnnxRuntimeSha256 = '78D447051E48BD2E1E778BBA378BEC4ECE11191C9E538CF7B2C4A4565E8F5581'

$Destination = [System.IO.Path]::GetFullPath($Destination)
New-Item -ItemType Directory -Force -Path $Destination | Out-Null

function Get-VerifiedDownload {
    param(
        [Parameter(Mandatory)][string]$Uri,
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][string]$Sha256
    )

    if (Test-Path -LiteralPath $Path) {
        $actual = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
        if ($actual -eq $Sha256) { return }
        throw "Existing dependency has the wrong SHA-256: $Path"
    }

    $temporary = "$Path.download"
    Invoke-WebRequest -Uri $Uri -OutFile $temporary
    $actual = (Get-FileHash -LiteralPath $temporary -Algorithm SHA256).Hash
    if ($actual -ne $Sha256) {
        Remove-Item -LiteralPath $temporary -Force
        throw "SHA-256 mismatch for $Uri`: expected $Sha256, got $actual"
    }
    Move-Item -LiteralPath $temporary -Destination $Path
}

$openCvArchive = Join-Path $Destination "opencv-$OpenCvVersion-windows.exe"
$onnxArchive = Join-Path $Destination "onnxruntime-win-x64-$OnnxRuntimeVersion.zip"
Get-VerifiedDownload `
    -Uri "https://github.com/opencv/opencv/releases/download/$OpenCvVersion/opencv-$OpenCvVersion-windows.exe" `
    -Path $openCvArchive `
    -Sha256 $OpenCvSha256
Get-VerifiedDownload `
    -Uri "https://github.com/microsoft/onnxruntime/releases/download/v$OnnxRuntimeVersion/onnxruntime-win-x64-$OnnxRuntimeVersion.zip" `
    -Path $onnxArchive `
    -Sha256 $OnnxRuntimeSha256

$openCvRoot = Join-Path $Destination 'opencv\build'
if (-not (Test-Path -LiteralPath (Join-Path $openCvRoot 'OpenCVConfig.cmake'))) {
    if (Test-Path -LiteralPath (Join-Path $Destination 'opencv')) {
        throw 'Incomplete OpenCV extraction already exists; clear the CI dependency cache and retry'
    }
    & $openCvArchive "-o$Destination" -y | Out-Host
}

$onnxRoot = Join-Path $Destination "onnxruntime-win-x64-$OnnxRuntimeVersion"
if (-not (Test-Path -LiteralPath (Join-Path $onnxRoot 'lib\onnxruntime.lib'))) {
    if (Test-Path -LiteralPath $onnxRoot) {
        throw 'Incomplete ONNX Runtime extraction already exists; clear the CI dependency cache and retry'
    }
    Expand-Archive -LiteralPath $onnxArchive -DestinationPath $Destination
}

if (-not (Test-Path -LiteralPath (Join-Path $openCvRoot 'x64\vc16\bin\opencv_world4100.dll'))) {
    throw 'The downloaded OpenCV package does not contain the required 4.10 vc16 runtime'
}
if (-not (Test-Path -LiteralPath (Join-Path $onnxRoot 'lib\onnxruntime.dll'))) {
    throw 'The downloaded ONNX Runtime package is incomplete'
}

if ($env:GITHUB_ENV) {
    $utf8 = [System.Text.UTF8Encoding]::new($false)
    [System.IO.File]::AppendAllText($env:GITHUB_ENV, "HISTORY_OPENCV_DIR=$openCvRoot`n", $utf8)
    [System.IO.File]::AppendAllText($env:GITHUB_ENV, "HISTORY_ONNXRUNTIME_ROOT=$onnxRoot`n", $utf8)
}

[pscustomobject]@{
    ok = $true
    openCvVersion = $OpenCvVersion
    openCvRoot = $openCvRoot
    onnxRuntimeVersion = $OnnxRuntimeVersion
    onnxRuntimeRoot = $onnxRoot
} | ConvertTo-Json -Compress
