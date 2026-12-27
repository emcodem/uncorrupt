# Runs build.sh in WSL: web\build\build.ps1 [fetch|ffmpeg|code|site|all] [-Distro Ubuntu] [-Jobs 10]
param([ValidateSet('fetch', 'ffmpeg', 'code', 'site', 'all')][string]$Step = 'all', [string]$Distro = 'Ubuntu', [int]$Jobs = 10)
wsl.exe -d $Distro --cd $PSScriptRoot -- env "JOBS=$Jobs" bash ./build.sh $Step
exit $LASTEXITCODE
