$ErrorActionPreference = "Stop"

$Root = Resolve-Path (Join-Path $PSScriptRoot "..\..")
$Build = Join-Path $Root "build-windows"
$Dist = Join-Path $Root "dist"

cmake -S $Root -B $Build -DCMAKE_BUILD_TYPE=Release
cmake --build $Build --config Release --parallel
cmake --install $Build --prefix $Dist --config Release

$windeployqt = Get-Command windeployqt -ErrorAction SilentlyContinue
if ($null -eq $windeployqt) {
    $qtBin = $env:QT_ROOT_DIR
    if ($qtBin) {
        $windeployqt = Join-Path $qtBin "windeployqt.exe"
    }
}
if ($null -eq $windeployqt -or -not (Test-Path $windeployqt)) {
    throw "windeployqt not found. Install a Qt 6 MSVC kit and put its bin directory on PATH."
}

& $windeployqt (Join-Path $Dist "bin\scampi.exe") --release --compiler-runtime --no-translations --no-opengl-sw

$zip = Join-Path $Root "scampi-windows-x64.zip"
if (Test-Path $zip) {
    Remove-Item $zip
}
Compress-Archive -Path (Join-Path $Dist "*") -DestinationPath $zip
Write-Host "Built $zip"
