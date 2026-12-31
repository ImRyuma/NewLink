# Builds NewLink's streaming components into build\stream (MSVC x64: Visual Studio 2022 or its Build Tools).
param([string[]]$Targets = @("driver"))
$ErrorActionPreference = "Stop"
$Targets = $Targets | ForEach-Object { $_ -split "," } | Where-Object { $_ }
$here = $PSScriptRoot
$repo = Split-Path $here -Parent
$out = Join-Path $repo "build\stream"
$obj = Join-Path $repo "build\obj\stream"
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "MSVC x64 build tools not found" }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$env:PATH = (Split-Path $vswhere) + ";" + $env:PATH
New-Item -ItemType Directory -Force $out, $obj | Out-Null
$flags = "/nologo /O2 /EHsc /std:c++17 /W4 /MT /DNDEBUG /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /wd4100"
foreach ($t in $Targets) {
  $extra = ""
  switch ($t) {
    "nl_test" {
      $srcs = @("tools\nl_test.cpp", "src\newlink_link.cpp", "src\encoder_mf.cpp", "src\audio.cpp") | ForEach-Object { "`"$(Join-Path $here $_)`"" }
      $libs = "ws2_32.lib d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib ole32.lib oleaut32.lib"
    }
    "audio_probe" { $srcs = @("`"$(Join-Path $here 'tools/audio_probe.cpp')`""); $libs = "ole32.lib" }
    "hand_test" { $srcs = @("`"$(Join-Path $here 'tools/hand_test.cpp')`""); $libs = ""; $extra = "/I`"$(Join-Path $repo 'third_party/openvr')`"" }
    "body_fb_test" { $srcs = @("`"$(Join-Path $here 'tools/body_fb_test.cpp')`""); $libs = ""; $extra = "/I`"$(Join-Path $repo 'third_party\openxr\include')`"" }
    "audio_dsp_test" { $srcs = @("`"$(Join-Path $here 'tools/audio_dsp_test.cpp')`"", "`"$(Join-Path $here 'src/audio.cpp')`""); $libs = "ole32.lib" }
    "mic_gain_test" { $srcs = @("`"$(Join-Path $here 'tools/mic_gain_test.cpp')`"", "`"$(Join-Path $here 'src/audio.cpp')`""); $libs = "ole32.lib" }
    "audio_test" { $srcs = @("`"$(Join-Path $here 'tools/audio_test.cpp')`"", "`"$(Join-Path $here 'src/audio.cpp')`""); $libs = "ole32.lib" }
    "rate_test" { $srcs = @("`"$(Join-Path $here 'tools/rate_test.cpp')`""); $libs = "" }
    "frame_budget_test" { $srcs = @("`"$(Join-Path $here 'tools/frame_budget_test.cpp')`""); $libs = "" }
    "calib_test" { $srcs = @("`"$(Join-Path $here 'tools/calib_test.cpp')`""); $libs = "" }
    "pacer_test" { $srcs = @("`"$(Join-Path $here 'tools/pacer_test.cpp')`""); $libs = "" }
    "udp_video_test" { $srcs = @("`"$(Join-Path $here 'tools/udp_video_test.cpp')`""); $libs = "" }
    "chaperone_test" { $srcs = @("`"$(Join-Path $here 'tools/chaperone_test.cpp')`""); $libs = "" }
    "hand_pointer_test" { $srcs = @("`"$(Join-Path $here 'tools/hand_pointer_test.cpp')`""); $libs = ""; $extra = "/I`"$(Join-Path $repo 'third_party/openxr/include')`"" }
    "headset_feedback_test" { $srcs = @("`"$(Join-Path $here 'tools/headset_feedback_test.cpp')`""); $libs = "" }
    "gpu_pacer_test" { $srcs = @("`"$(Join-Path $here 'tools/gpu_pacer_test.cpp')`""); $libs = "" }
    "auth_test" { $srcs = @("`"$(Join-Path $here 'tools/auth_test.cpp')`"", "`"$(Join-Path $here 'src/newlink_link.cpp')`""); $libs = "ws2_32.lib" }
    "keyboard_test" { $srcs = @("`"$(Join-Path $here 'tools/keyboard_test.cpp')`""); $libs = "user32.lib"; $extra = "/utf-8" }
    "motion_test" { $srcs = @("`"$(Join-Path $here 'tools/motion_test.cpp')`""); $libs = ""; $extra = "/I`"$(Join-Path $repo 'third_party/openxr/include')`"" }
    "update_test" { $srcs = @("`"$(Join-Path $here 'tools/update_test.cpp')`""); $libs = "" }
    "performance_test" { $srcs = @("`"$(Join-Path $here 'tools/performance_test.cpp')`""); $libs = "" }
    "space_warp_test" { $srcs = @("`"$(Join-Path $here 'tools/space_warp_test.cpp')`""); $libs = "" }
    "chroma_key_test" { $srcs = @("`"$(Join-Path $here 'tools/chroma_key_test.cpp')`""); $libs = "" }
    "warp_test" { $srcs = @("`"$(Join-Path $here 'tools/warp_test.cpp')`""); $libs = "" }
    "fovea_test" { $srcs = @("`"$(Join-Path $here 'tools/fovea_test.cpp')`""); $libs = "" }
    "tcp_probe" { $srcs = @("`"$(Join-Path $here 'tools/tcp_probe.cpp')`""); $libs = "ws2_32.lib" }
    "enc_rate_test" { $srcs = @("`"$(Join-Path $here 'tools/enc_rate_test.cpp')`"", "`"$(Join-Path $here 'src/encoder_mf.cpp')`""); $libs = "d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib ole32.lib oleaut32.lib" }
    "newlink_analyzer" {
      $srcs = @("analyzer\analyzer.cpp", "src\encoder_mf.cpp") | ForEach-Object { "`"$(Join-Path $here $_)`"" }
      $libs = "d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib ole32.lib oleaut32.lib advapi32.lib winmm.lib"
    }
    "d3d12_enc_test" {
      $srcs = @("tools\d3d12_enc_test.cpp", "src\encoder_mf.cpp", "src\encoder_nvenc.cpp", "src\encoder_d3d12.cpp", "src\hevc_headers.cpp") | ForEach-Object { "`"$(Join-Path $here $_)`"" }
      $libs = "d3d11.lib d3d12.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib ole32.lib oleaut32.lib windowscodecs.lib"; $extra = "/I`"$(Join-Path $repo 'third_party/nvenc')`""
    }
    "newlink_desktop" {
      $srcs = @("desktop\desktop.cpp", "desktop\runtime_stream.cpp", "desktop\cable_switch.cpp", "src\encoder_mf.cpp", "src\encoder_nvenc.cpp", "src\audio.cpp", "src\newlink_link.cpp") | ForEach-Object { "`"$(Join-Path $here $_)`"" }
      $libs = "ws2_32.lib d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib ole32.lib oleaut32.lib user32.lib gdi32.lib winmm.lib"; $extra = "/I`"$(Join-Path $repo 'third_party/nvenc')`""
    }
    "compositor_test" {
      $srcs = @("tools\compositor_test.cpp", "runtime\compositor.cpp") | ForEach-Object { "`"$(Join-Path $here $_)`"" }
      $libs = "d3d11.lib dxgi.lib d3dcompiler.lib"
      $extra = "/W3 /I`"$(Join-Path $repo 'third_party\openxr\include')`" /I`"$(Join-Path $repo 'third_party\xr-utility')`" /I`"$(Join-Path $repo 'third_party\vulkan\include')`" /I`"$(Join-Path $repo 'third_party\opengl\include')`""
    }
    "xr_tester" { $srcs = @("`"$(Join-Path $here 'tools/xr_tester.cpp')`""); $libs = "d3d11.lib dxgi.lib d3dcompiler.lib" }
    "nl_runtime_test" { $srcs = @("`"$(Join-Path $here 'tools/nl_runtime_test.cpp')`""); $libs = "d3d11.lib dxgi.lib winmm.lib" }
    "runtime" {
      # NewLink's OpenXR runtime (fork of VDXR, see runtime/README.md): Khronos OpenXR headers and Microsoft's XrUtility
      # headers from third_party.
      $srcs = (Get-ChildItem (Join-Path $here "runtime\*.cpp"), (Join-Path $here "runtime\framework\*.cpp")) | ForEach-Object { "`"$($_.FullName)`"" }
      $libs = "d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib opengl32.lib advapi32.lib shell32.lib ole32.lib winmm.lib dxguid.lib"
      $extra = "/W3 /wd4996 /DRUNTIME_NAMESPACE=newlink_openxr /I`"$(Join-Path $here 'runtime')`" /I`"$(Join-Path $repo 'third_party\openxr\include')`" /I`"$(Join-Path $repo 'third_party\xr-utility')`" /I`"$(Join-Path $repo 'third_party\vulkan\include')`" /I`"$(Join-Path $repo 'third_party\opengl\include')`""
    }
    "driver" {
      $srcs = @("driver\driver.cpp", "driver\server.cpp", "src\encoder_mf.cpp", "src\encoder_nvenc.cpp", "src\encoder_d3d12.cpp", "src\hevc_headers.cpp", "src\audio.cpp", "src\newlink_link.cpp") | ForEach-Object { "`"$(Join-Path $here $_)`"" }
      $libs = "ws2_32.lib d3d11.lib d3d12.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib ole32.lib oleaut32.lib advapi32.lib d3dcompiler.lib"
    }
    default { throw "unknown target $t" }
  }
  if ($t -eq "driver") {
    $drv = Join-Path $out "newlink"
    New-Item -ItemType Directory -Force (Join-Path $drv "bin\win64") | Out-Null
    $exe = Join-Path $drv "bin\win64\driver_newlink.dll"
    $inc = Join-Path $repo "third_party\openvr"
    $nvinc = Join-Path $repo "third_party\nvenc"
    $cmd = "`"$vcvars`" >nul && cl $flags /LD /I`"$inc`" /I`"$nvinc`" /Fo`"$obj/`" $($srcs -join ' ') /link /OUT:`"$exe`" /IMPLIB:`"$obj/driver.lib`" $libs"
  } elseif ($t -eq "runtime") {
    $rt = Join-Path $out "openxr"
    $robj = Join-Path $obj "runtime"
    New-Item -ItemType Directory -Force $rt, $robj | Out-Null
    $exe = Join-Path $rt "newlink-openxr.dll"
    $cmd = "`"$vcvars`" >nul && cl $flags $extra /LD /Fo`"$robj/`" $($srcs -join ' ') /link /OUT:`"$exe`" /DEF:`"$(Join-Path $here 'runtime\newlink-openxr.def')`" /IMPLIB:`"$robj/newlink-openxr.lib`" $libs"
  } else {
    $exe = Join-Path $out "$t.exe"
    $cmd = "`"$vcvars`" >nul && cl $flags $extra /Fo`"$obj/`" $($srcs -join ' ') /link /OUT:`"$exe`" $libs"
  }
  cmd /c $cmd
  if ($LASTEXITCODE -ne 0) { throw "build of $t failed" }
  if ($t -eq "driver") {
    Copy-Item (Join-Path $here "driver\driver.vrdrivermanifest") $drv -Force
    Copy-Item (Join-Path $here "driver/resources") $drv -Recurse -Force
  }
  if ($t -eq "runtime") { Copy-Item (Join-Path $here "runtime\newlink-openxr.json") $rt -Force }
  if ($t -eq "xr_tester") {   # the OpenXR loader built by tools/build-hello-xr.ps1
    $loader = Join-Path $repo "build\hello_xr\openxr_loader.dll"
    if (Test-Path (Join-Path $out "openxr_loader.dll")) { } elseif (Test-Path $loader) { Copy-Item $loader $out } else { Write-Warning "xr_tester needs openxr_loader.dll next to it: run stream/tools/build-hello-xr.ps1 first" }
  }
  Write-Host "built $exe"
}
