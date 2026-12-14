# Zips one build into dist\ with the license notices of everything linked into it.
#   scripts\package.ps1 -Build build -Arch x64
#   scripts\package.ps1 -Build build-xp -Arch winxp -MinGW C:\tools\mingw32
param(
    [Parameter(Mandatory)] [string]$Build,
    [Parameter(Mandatory)] [string]$Arch,
    [string]$MinGW
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$version = [regex]::Match((Get-Content "$root\CMakeLists.txt" -Raw), 'project\(ChipWrite VERSION ([0-9.]+)').Groups[1].Value
$name = "ChipWrite-$version-windows-$Arch"
$out = "$root\dist\$name"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force $out | Out-Null

Copy-Item "$root\$Build\chipwrite.exe", "$root\$Build\chipwrite-render.exe", "$root\LICENSE", "$root\README.md" $out

$notices = [ordered]@{
    'SDL' = "$root\$Build\_deps\sdl3-src\LICENSE.txt"
    'Dear ImGui' = "$root\$Build\_deps\imgui-src\LICENSE.txt"
    'libogg' = "$root\$Build\_deps\ogg-src\COPYING"
    'libvorbis' = "$root\$Build\_deps\vorbis-src\COPYING"
    'libFLAC' = "$root\$Build\_deps\flac-src\COPYING.Xiph"
}
if ($MinGW) {
    $notices['MinGW-w64 runtime'] = "$MinGW\licenses\mingw-w64\COPYING.MinGW-w64-runtime.txt"
    $notices['GCC runtime exception'] = "$MinGW\licenses\gcc\COPYING.RUNTIME"
    $notices['GNU GPL 3 (referred to by the exception)'] = "$MinGW\licenses\gcc\COPYING3"
    & "$MinGW\bin\strip.exe" "$out\chipwrite.exe" "$out\chipwrite-render.exe"
}
$text = "ChipWrite includes the following libraries.`r`n"
foreach ($library in $notices.Keys) {
    $text += "`r`n`r`n==================== $library ====================`r`n`r`n" + (Get-Content $notices[$library] -Raw)
}
Set-Content "$out\THIRD-PARTY-LICENSES.txt" $text -Encoding utf8

Compress-Archive -Path "$out\*" -DestinationPath "$root\dist\$name.zip" -Force
"$root\dist\$name.zip"
