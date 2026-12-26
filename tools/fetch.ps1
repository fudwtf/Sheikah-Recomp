$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$tp = Join-Path $root "third_party"
New-Item -ItemType Directory -Force $tp | Out-Null

function Invoke-Git {
    git @args
    if ($LASTEXITCODE -ne 0) { throw "git $args failed" }
}

$cemu = Join-Path $tp "cemu"
$cemuCommit = "a53cf0ece75964aa361056edab46f281dcc0bc44"
if (Test-Path (Join-Path $cemu "src")) {
    Write-Host "third_party/cemu is there already. Delete it to fetch it again."
} else {
    Invoke-Git init -q $cemu
    Invoke-Git -C $cemu fetch -q --depth 1 https://github.com/cemu-project/Cemu.git $cemuCommit
    Invoke-Git -C $cemu -c advice.detachedHead=false checkout -q --force $cemuCommit
    Invoke-Git -C $cemu apply --whitespace=nowarn (Join-Path $root "patches/cemu-mingw.patch")
    Invoke-Git -C $cemu apply --whitespace=nowarn (Join-Path $root "patches/cemu-sheikah.patch")
}

$imgui = Join-Path $tp "imgui"
if (-not (Test-Path (Join-Path $imgui "imgui.cpp"))) {
    Invoke-Git -c advice.detachedHead=false clone -q --depth 1 --branch v1.91.5 https://github.com/ocornut/imgui.git $imgui
}

$headers = @(
    @{ To = "dlss"; From = "NVIDIA/DLSS/9981c6350dc58c0ce21f024fd65e31e851c31689"; Files = @{
        "LICENSE.txt" = "LICENSE.txt"
        "include/nvsdk_ngx.h" = "include/nvsdk_ngx.h"
        "include/nvsdk_ngx_defs.h" = "include/nvsdk_ngx_defs.h"
        "include/nvsdk_ngx_defs_vk.h" = "include/nvsdk_ngx_defs_vk.h"
        "include/nvsdk_ngx_helpers.h" = "include/nvsdk_ngx_helpers.h"
        "include/nvsdk_ngx_helpers_vk.h" = "include/nvsdk_ngx_helpers_vk.h"
        "include/nvsdk_ngx_loader.h" = "include/nvsdk_ngx_loader.h"
        "include/nvsdk_ngx_params.h" = "include/nvsdk_ngx_params.h"
        "include/nvsdk_ngx_standalone_common.h" = "include/nvsdk_ngx_standalone_common.h"
        "include/nvsdk_ngx_vk.h" = "include/nvsdk_ngx_vk.h" } },
    @{ To = "fsr"; From = "GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55"; Files = @{
        "LICENSE.txt" = "sdk/LICENSE.txt"
        "include/ffx_api/ffx_api.h" = "ffx-api/include/ffx_api/ffx_api.h"
        "include/ffx_api/ffx_api_types.h" = "ffx-api/include/ffx_api/ffx_api_types.h"
        "include/ffx_api/ffx_framegeneration.h" = "ffx-api/include/ffx_api/ffx_framegeneration.h"
        "include/ffx_api/ffx_upscale.h" = "ffx-api/include/ffx_api/ffx_upscale.h"
        "include/ffx_api/vk/ffx_api_vk.h" = "ffx-api/include/ffx_api/vk/ffx_api_vk.h" } },
    @{ To = "xess"; From = "intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0"; Files = @{
        "LICENSE.txt" = "LICENSE.txt"
        "include/xess/xess.h" = "inc/xess/xess.h"
        "include/xess/xess_vk.h" = "inc/xess/xess_vk.h" } }
)
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$web = New-Object Net.WebClient
foreach ($sdk in $headers) {
    foreach ($file in $sdk.Files.Keys) {
        $to = Join-Path $tp "$($sdk.To)/$file"
        if (Test-Path $to) { continue }
        New-Item -ItemType Directory -Force (Split-Path -Parent $to) | Out-Null
        $web.DownloadFile("https://raw.githubusercontent.com/$($sdk.From)/$($sdk.Files[$file])", $to)
    }
}
$fsr = Join-Path $tp "fsr/amd_fidelityfx_vk.dll"
if (-not (Test-Path $fsr)) {
    $part = "$fsr.part"
    $web.DownloadFile("https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55/PrebuiltSignedDLL/amd_fidelityfx_vk.dll", $part)
    if ((Get-FileHash $part -Algorithm SHA256).Hash -ne "A1624CC4238FEF046F30C4D80CE3F47BE63FC5F5373F49E3EE9EDB9960F54C78") { throw "amd_fidelityfx_vk.dll is not the expected file" }
    Move-Item $part $fsr
}
Write-Host "third_party ready"
