# Gathers the window program and everything it needs in build_gui\package: gui\package.ps1 [-Build DIR]
# Build first with gui\build.cmd. Nothing is installed, signed or published.
param([string]$Build = "$PSScriptRoot\..\build_gui")
$ErrorActionPreference = 'Stop'
$from = Join-Path (Resolve-Path $Build) 'gui'
$to = Join-Path (Resolve-Path $Build) 'package'
if (Test-Path $to) { Remove-Item -Recurse -Force $to }
New-Item -ItemType Directory "$to\licenses" | Out-Null
Copy-Item "$from\uncorrupt-window.exe" $to
Copy-Item "$(Resolve-Path $Build)\core\cli\uncorrupt.exe" $to      # the command line
# The FFmpeg this build used: our own (native\ffmpeg.cmd) is inside the program, the downloaded package comes as DLLs
$ffmpeg = (Select-String -Path (Join-Path $Build 'CMakeCache.txt') -Pattern '^UNCORRUPT_FFMPEG_DIR:[^=]*=(.+)$').Matches[0].Groups[1].Value
$own = Test-Path "$ffmpeg\build.txt"
if (-not $own) { foreach ($name in 'avcodec', 'avformat', 'avutil', 'swresample') { Copy-Item "$ffmpeg\bin\$name-*.dll" $to } }
# The program shows the same texts, but whoever only sees the folder needs them too
$webview = Get-ChildItem "$PSScriptRoot\..\third_party" -Directory -Filter 'webview2-*' | Sort-Object LastWriteTime | Select-Object -Last 1
Copy-Item "$PSScriptRoot\..\LICENSE" "$to\licenses\GPL-2.0.txt"
if ($own) { Copy-Item "$ffmpeg\LICENSE.md" "$to\licenses\ffmpeg-LICENSE.md" } else { Copy-Item "$ffmpeg\LICENSE.txt" "$to\licenses\GPL-3.0.txt" }
Copy-Item "$from\page\FFMPEG.txt" "$to\licenses"
Copy-Item "$($webview.FullName)\LICENSE.txt" "$to\licenses\WebView2.txt"
Copy-Item "$($webview.FullName)\NOTICE.txt" "$to\licenses\WebView2-NOTICE.txt"
$files = Get-ChildItem $to -Recurse -File
$files | ForEach-Object { '{0,12:N0}  {1}' -f $_.Length, $_.FullName.Substring($to.Length + 1) }
'{0:N1} MB in {1}' -f (($files | Measure-Object Length -Sum).Sum / 1MB), $to
