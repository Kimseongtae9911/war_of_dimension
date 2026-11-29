. "$PSScriptRoot/Development.ps1"
$msbuild = Get-WodMSBuild
& $msbuild "$script:RepoRoot/tools/server_lab/native/ServerLabDecoder.vcxproj" /p:Configuration=Release /p:Platform=x64 /nologo
if ($LASTEXITCODE -ne 0) { throw 'Server Lab decoder 빌드 실패' }
