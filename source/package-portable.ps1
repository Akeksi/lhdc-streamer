param(
    [Parameter(Mandatory = $true)][string]$Executable,
    [Parameter(Mandatory = $true)][string]$Destination
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$root = Split-Path -Parent $PSScriptRoot
$files = [ordered]@{
    'lhdc_streamer.exe'                  = $Executable
    'GETTING-STARTED.md'                  = Join-Path $PSScriptRoot 'distribution/GETTING-STARTED.md'
    'THIRD-PARTY-NOTICES.txt'             = Join-Path $PSScriptRoot 'distribution/THIRD-PARTY-NOTICES.txt'
    'licenses/BTstack.txt'               = Join-Path $PSScriptRoot 'third_party/btstack/LICENSE'
    'licenses/LHDC-Encoder-Apache-2.0.txt' = Join-Path $PSScriptRoot 'third_party/lhdcv5-encoder/LICENSE'
}
foreach ($name in @(
    'README.md', 'Start.bat', 'Start in background.bat', 'Stop.bat',
    'Pair and start.bat', 'Buds status.bat', 'Noise cancelling.bat',
    'Transparency.bat', 'Noise control off.bat'
)) {
    $files[$name] = Join-Path $root $name
}

# Use an explicit list so local firmware, preferences, logs and keys cannot enter the ZIP.
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
$temp = "$target.$([guid]::NewGuid().ToString('N')).tmp"
try {
    $zip = [IO.Compression.ZipFile]::Open($temp, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($entry in $files.GetEnumerator()) {
            $inputFile = (Resolve-Path -LiteralPath $entry.Value).Path
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, $inputFile, $entry.Key, [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally {
        $zip.Dispose()
    }
    Move-Item -LiteralPath $temp -Destination $target -Force
    Write-Output "Created $target"
} finally {
    if (Test-Path -LiteralPath $temp -PathType Leaf) {
        Remove-Item -LiteralPath $temp
    }
}
