param(
    [string]$Build = "build",
    [string]$Out = "dist"
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$exe = Join-Path $Build "SheikahRecomp.exe"
$builder = Join-Path $Build "SheikahBuilder.exe"
foreach ($f in $exe, $builder) { if (-not (Test-Path $f)) { throw "Build first: $f not found" } }
$version = (Select-String -Path CMakeLists.txt -Pattern 'project\(SheikahRecomp VERSION ([0-9.]+)').Matches[0].Groups[1].Value
$name = "SheikahRecomp-$version"
$dest = Join-Path $Out $name
if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
New-Item -ItemType Directory -Force $dest | Out-Null

Copy-Item $builder $dest
Get-ChildItem $Build -Filter *.dll | Where-Object Name -notmatch "^(nvngx_|amd_fidelityfx|libxess)" | Copy-Item -Destination $dest
Get-ChildItem assets | Copy-Item -Recurse -Destination $dest
Copy-Item -Recurse licenses (Join-Path $dest "licenses")
Copy-Item README.md, THIRD_PARTY_NOTICES.md, recomplauncher.json $dest
if (Test-Path docs) { Copy-Item -Recurse docs (Join-Path $dest "docs") }
python tools/package_builder.py --build $Build --out $dest
if ($LASTEXITCODE -ne 0) { throw "package_builder.py failed" }

$compiler = (Select-String -Path (Join-Path $Build "CMakeCache.txt") -Pattern "^CMAKE_CXX_COMPILER:\w+=(.*)$").Matches[0].Groups[1].Value
$msysLicenses = Join-Path (Split-Path (Split-Path $compiler)) "share\licenses"
if (Test-Path $msysLicenses) {
    $map = @{
        "SDL3" = "SDL3"; "glslang" = "glslang"; "libSPIRV-Tools" = "spirv-tools"; "libfmt" = "fmt";
        "libzstd" = "zstd"; "libcrypto" = "openssl"; "libssl" = "openssl"; "zlib1" = "zlib"; "libz" = "zlib";
        "libiconv" = "libiconv"; "libwinpthread" = "winpthreads"; "libboost" = "boost"; "vulkan" = "vulkan-loader"
    }
    $licDest = Join-Path $dest "licenses"
    foreach ($lib in "fmt", "boost", "glm", "vulkan-headers") {
        Copy-Item -Recurse (Join-Path $msysLicenses $lib) (Join-Path $licDest $lib) -ErrorAction Stop
    }
    foreach ($dll in Get-ChildItem $dest -Filter *.dll) {
        foreach ($k in $map.Keys) {
            if ($dll.Name -like "$k*") {
                $src = Join-Path $msysLicenses $map[$k]
                $to = Join-Path $licDest $map[$k]
                if ((Test-Path $src) -and -not (Test-Path $to)) { Copy-Item -Recurse $src $to }
            }
        }
    }
}

$zip = Join-Path $Out "$name-windows-x64.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
& "$env:SystemRoot\System32\tar.exe" -a -c -f $zip -C $Out $name
if ($LASTEXITCODE -ne 0) { throw "The zip could not be written" }
$size = [math]::Round((Get-Item $zip).Length / 1MB, 1)
Write-Host "Packaged $dest and $zip ($size MB)"
