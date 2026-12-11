param(
    [Parameter(Mandatory=$false)]
    [string]$BuildDir = "$PSScriptRoot\..\build-win"
)

$ErrorActionPreference = "Stop"
$JsonPath = (Resolve-Path (Join-Path $BuildDir "VkLayer_ingame_translator.json")).Path
$RegPath = "HKCU:\Software\Khronos\Vulkan\ImplicitLayers"

if (-not (Test-Path $RegPath)) {
    New-Item -Path $RegPath -Force | Out-Null
}
New-ItemProperty -Path $RegPath -Name $JsonPath -Value 0 -PropertyType DWord -Force | Out-Null

Write-Host "Registered VK_LAYER_INGAME_TRANSLATOR in $RegPath -> $JsonPath"
Write-Host "Run your Vulkan or DXVK game with ENABLE_INGAME_TRANSLATOR=1"
