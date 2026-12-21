[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$UppSrc,
    [string]$Umk = 'umk.exe',
    [string]$Ui = "$PSScriptRoot/../../upp_Ui",
    [string]$Animation = "$PSScriptRoot/../../upp_animation",
    [string]$Method = "$PSScriptRoot/../CLANGx64_Vulkan.bm",
    [string]$OutputDir = "$PSScriptRoot/../build/windows",
    [switch]$BuildOnly
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/..").Path
$roots = "$root/render", "$root/examples", "$root/tests", "$root/tools", $Ui, $Animation, $UppSrc
$nests = ($roots | ForEach-Object { (Resolve-Path -LiteralPath $_).Path }) -join ','
$methodPath = (Resolve-Path -LiteralPath $Method).Path
$out = (New-Item -ItemType Directory -Force -Path $OutputDir).FullName
# UMK can reuse incompatible objects when two nests have the same package names.
# Use a separate cache for each resolved source layout and compiler configuration.
$key = "$nests|$methodPath|$((Get-FileHash -LiteralPath $methodPath).Hash)"
$sha = [System.Security.Cryptography.SHA256]::Create()
try {
    $digest = $sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($key))
    $cache = Join-Path $out ('cache-' + [BitConverter]::ToString($digest, 0, 8).Replace('-', ''))
} finally {
    $sha.Dispose()
}
$console = 'RenderRhiTest','RenderSceneTest','Ui3DViewCameraTest','VulkanProbe','RenderShaderBake'
$gui = 'Ui3DViewDemo','GpuSurfaceDemo','RendererShowcase','GpuUiGallery','GpuCtrlPresentationTest','Ui3DMaterialTest','VulkanSurfaceProbe'
foreach ($pkg in ($gui + $console)) {
    $flags = if ($pkg -eq 'GpuUiGallery') { '+GUI,GPUUI,CFONTS' }
             elseif ($pkg -in $console) { '+CONSOLE' } else { '+GUI' }
    Write-Host "Building $pkg"
    & $Umk $nests $pkg $methodPath --out-dir $cache -rH8 $flags "$out/$pkg.exe"
    if ($LASTEXITCODE -ne 0) { throw "Build failed for $pkg ($LASTEXITCODE)" }
}
if ($BuildOnly) { return }

function Invoke-RendererCheck([string]$Package, [string]$Arguments = '') {
    Write-Host "Running $Package $Arguments"
    $options = @{FilePath="$out/$Package.exe"; WorkingDirectory=$out; PassThru=$true; NoNewWindow=$true}
    if ($Arguments) { $options.ArgumentList = $Arguments }
    $process = Start-Process @options
    if (!$process.WaitForExit(180000)) {
        throw "$Package exceeded 180 seconds. Inspect process $($process.Id)."
    }
    if ($process.ExitCode -ne 0) { throw "$Package failed ($($process.ExitCode))" }
}
Invoke-RendererCheck RenderRhiTest
Invoke-RendererCheck RenderSceneTest
Invoke-RendererCheck Ui3DViewCameraTest
Invoke-RendererCheck VulkanProbe '--create-device --validation'
Invoke-RendererCheck VulkanSurfaceProbe '--cycles 3 --validation'
Invoke-RendererCheck GpuCtrlPresentationTest
Invoke-RendererCheck Ui3DMaterialTest '--output material-default'
$previous = $env:UPP_RENDER_VULKAN_RAY_QUERY
try {
    $env:UPP_RENDER_VULKAN_RAY_QUERY = 'off'
    Invoke-RendererCheck Ui3DMaterialTest '--output material-software'
} finally {
    $env:UPP_RENDER_VULKAN_RAY_QUERY = $previous
}
Invoke-RendererCheck Ui3DViewDemo '--smoke --validation'
Invoke-RendererCheck Ui3DViewDemo '--lighting --smoke --validation'
Invoke-RendererCheck GpuSurfaceDemo '--self-test'
Invoke-RendererCheck GpuUiGallery '--qualify-ui --validation'
Write-Host "Checks passed. Open $out/RendererShowcase.exe for the visual comparison."
