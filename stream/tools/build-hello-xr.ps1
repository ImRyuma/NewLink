# Builds Khronos' hello_xr sample (OpenXR-SDK-Source, Apache 2.0) with its OpenXR loader into build\hello_xr, to test
# NewLink's OpenXR runtime (stream/runtime) with a real OpenXR app: world cubes, a cube in each hand (squeeze to shrink
# it, with haptics), Menu quits. Needs git, Python with `pip install cmake ninja`, and the MSVC x64 build tools.
#   powershell -ExecutionPolicy Bypass -File stream/tools/build-hello-xr.ps1 [-SdkSource <OpenXR-SDK-Source checkout>]
# Run: see stream/runtime/README.md ("Trying it").
param([string]$SdkSource = "", [string]$Tag = "release-1.1.65")
$ErrorActionPreference = "Stop"
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$out = Join-Path $repo "build\hello_xr"
if (-not $SdkSource) {
  $SdkSource = Join-Path $out "OpenXR-SDK-Source"
  if (-not (Test-Path $SdkSource)) { git clone --depth 1 --branch $Tag https://github.com/KhronosGroup/OpenXR-SDK-Source.git $SdkSource }
}
$cmakeBin = (python -c "import cmake; print(cmake.CMAKE_BIN_DIR)")
$ninjaBin = (python -c "import ninja; print(ninja.BIN_DIR)")
if (-not $cmakeBin -or -not $ninjaBin) { throw "run: python -m pip install --user cmake ninja" }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "MSVC x64 build tools not found" }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$env:PATH = (Split-Path $vswhere) + ";" + $env:PATH   # vcvars64 calls vswhere
$bld = Join-Path $out "build"
# Vulkan without the Vulkan SDK: Khronos' headers from third_party and an import library made from the system's
# Vulkan loader (vulkan-1.dll comes with the GPU driver).
$vulkanArgs = ""
$vkDll = Join-Path $env:SystemRoot "System32\vulkan-1.dll"
if (-not $env:VULKAN_SDK -and (Test-Path $vkDll)) {
  $vk = Join-Path $out "vulkan"
  New-Item -ItemType Directory -Force $vk | Out-Null
  $exports = cmd /c "`"$vcvars`" >nul && dumpbin /nologo /exports `"$vkDll`""
  $names = $exports | Select-String -Pattern '\s(vk\w+)\s*$' | ForEach-Object { $_.Matches[0].Groups[1].Value } | Sort-Object -Unique
  Set-Content -Encoding ascii (Join-Path $vk "vulkan-1.def") (@("LIBRARY vulkan-1", "EXPORTS") + $names)
  cmd /c "`"$vcvars`" >nul && lib /nologo /def:`"$vk\vulkan-1.def`" /machine:x64 /out:`"$vk\vulkan-1.lib`"" | Out-Null
  $vulkanArgs = "`"-DVulkan_INCLUDE_DIR=$(Join-Path $repo 'third_party\vulkan\include')`" `"-DVulkan_LIBRARY=$vk\vulkan-1.lib`""
}
$cmake = Join-Path $cmakeBin "cmake.exe"
$ninja = Join-Path $ninjaBin "ninja.exe"
$cmd = "`"$vcvars`" >nul && `"$cmake`" -S `"$SdkSource`" -B `"$bld`" -G Ninja `"-DCMAKE_MAKE_PROGRAM=$ninja`" -DCMAKE_BUILD_TYPE=Release -DBUILD_CONFORMANCE_TESTS=OFF -DDYNAMIC_LOADER=ON $vulkanArgs && " +
  "`"$cmake`" --build `"$bld`" --target hello_xr"
cmd /c $cmd
if ($LASTEXITCODE) { throw "hello_xr build failed" }
$exe = Join-Path $bld "src\tests\hello_xr\hello_xr.exe"
Copy-Item $exe, (Join-Path $bld "src\loader\openxr_loader.dll") $out -Force
Write-Host "Built $(Join-Path $out 'hello_xr.exe'). Run it with: hello_xr.exe -g D3D11 (or D3D12, Vulkan, Vulkan2, OpenGL)"
