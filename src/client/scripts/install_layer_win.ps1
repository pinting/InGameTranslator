# Registers the Vulkan layer system-wide for the current user, as an alternative to dropping
# vulkan-1.dll next to a game. The layer is then active in every Vulkan application; set
# DISABLE_INGAME_TRANSLATOR=1 to turn it off for one. Use -Uninstall to remove it.
param(
    [string]$Dir = $PSScriptRoot,
    [switch]$Uninstall
)
$ErrorActionPreference = "Stop"
$Key = "HKCU:\Software\Khronos\Vulkan\ImplicitLayers"
$Json = (Resolve-Path (Join-Path $Dir "igt_layer.json")).Path

if ($Uninstall) {
    Remove-ItemProperty -Path $Key -Name $Json -ErrorAction SilentlyContinue
    Write-Host "Unregistered $Json"
} else {
    if (-not (Test-Path $Key)) { New-Item -Path $Key -Force | Out-Null }
    New-ItemProperty -Path $Key -Name $Json -Value 0 -PropertyType DWord -Force | Out-Null
    Write-Host "Registered VK_LAYER_INGAME_TRANSLATOR -> $Json"
}
