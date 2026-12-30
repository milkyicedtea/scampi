$ErrorActionPreference = "Stop"

$Root = Resolve-Path (Join-Path $PSScriptRoot "..\..")
$Build = Join-Path $Root "build-windows"
$Stage = Join-Path $Build "stage"
$Dist = Join-Path $Root "dist"

$Version = (Select-String -Path (Join-Path $Root "CMakeLists.txt") -Pattern "project\(Scampi VERSION ([0-9.]+)").Matches[0].Groups[1].Value
$Setup = Join-Path $Dist "scampi-$Version-windows-x64-setup.exe"
$Zip = Join-Path $Dist "scampi-windows-x64.zip"

function Find-Tool($Name, $Fallback) {
    $found = (Get-Command $Name -ErrorAction SilentlyContinue).Source
    if ($found) { return $found }
    if (Test-Path $Fallback) { return $Fallback }
    throw "$Name not found, see packaging/windows/README.md"
}
$windeployqt = Find-Tool "windeployqt" "$env:QT_ROOT_DIR\bin\windeployqt.exe"
$makensis = Find-Tool "makensis" "${env:ProgramFiles(x86)}\NSIS\makensis.exe"

# $ErrorActionPreference ignores the exit codes of native programs.
cmake -S $Root -B $Build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
cmake --build $Build --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
cmake --install $Build --prefix $Stage --config Release
if ($LASTEXITCODE -ne 0) { throw "cmake install failed" }

& $windeployqt (Join-Path $Stage "bin\scampi.exe") --release --no-compiler-runtime --no-translations --no-opengl-sw
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed" }

New-Item -ItemType Directory -Force $Dist | Out-Null
Compress-Archive -Force -Path (Join-Path $Stage "*") -DestinationPath $Zip
& $makensis /WX "/DVERSION=$Version" "/DSTAGE=$Stage" "/DOUTFILE=$Setup" (Join-Path $PSScriptRoot "scampi.nsi")
if ($LASTEXITCODE -ne 0) { throw "makensis failed" }
Write-Host "Built $Setup and $Zip"
