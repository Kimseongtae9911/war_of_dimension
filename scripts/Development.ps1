Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$script:RepoRoot = Split-Path $PSScriptRoot -Parent

function Get-WodMSBuild {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio Installer의 vswhere.exe가 필요합니다.' }
    $installation = & $vswhere -latest -products '*' -version '[18.0,19.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $installation) { throw 'Visual Studio 2026의 Desktop development with C++ 워크로드가 필요합니다.' }
    return Join-Path $installation 'MSBuild\Current\Bin\MSBuild.exe'
}

function Get-WodPython([string] $Python = '') {
    if ($Python) {
        $candidates = @((Get-Command $Python -ErrorAction Stop).Source)
    } else {
        $candidates = @()
        foreach ($name in @('python', 'python3')) {
            $command = Get-Command $name -ErrorAction SilentlyContinue
            if ($command -and $command.Source -notlike '*\Microsoft\WindowsApps\*') { $candidates += $command.Source }
        }
        # Codex에 이미 설치된 런타임이 있으면 재사용한다. 다운로드·설치는 하지 않는다.
        $bundled = Join-Path $env:USERPROFILE '.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe'
        if (Test-Path -LiteralPath $bundled) { $candidates += $bundled }
    }
    foreach ($candidate in ($candidates | Select-Object -Unique)) {
        if ($candidate -like '*\Microsoft\WindowsApps\*') { continue }
        & $candidate -c 'import sys; sys.exit(0 if sys.version_info >= (3, 12) else 1)'
        if ($LASTEXITCODE -eq 0) { return $candidate }
    }
    throw 'Python 3.12 이상이 필요합니다. -Python에 실제 python.exe 경로를 지정하세요.'
}

# The local launcher pins a separate user-store certificate for each server role.
function Get-WodLocalPeerPin([string] $Module) {
    $rootHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($script:RepoRoot))).Substring(0,16)
    $subject = "CN=WodLocal-$rootHash-$Module"
    $cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object {
        $_.Subject -eq $subject -and $_.HasPrivateKey -and $_.NotAfter -gt [DateTime]::Now.AddDays(1)
    } | Sort-Object NotAfter -Descending | Select-Object -First 1
    if (-not $cert) {
        $cert = New-SelfSignedCertificate -Type Custom -Subject $subject -CertStoreLocation Cert:\CurrentUser\My -KeyAlgorithm RSA -KeyLength 2048 -KeyExportPolicy NonExportable -HashAlgorithm SHA256 -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.1,1.3.6.1.5.5.7.3.2') -KeyUsage DigitalSignature,KeyEncipherment -NotAfter ([DateTime]::Now.AddMonths(3))
    }
    return $cert.GetCertHashString([Security.Cryptography.HashAlgorithmName]::SHA256)
}

function Get-WodModules {
    return @(
        @{ Name = 'MatchServer'; Project = 'Match_Server'; Directory = 'Server/Match_Server' },
        @{ Name = 'LobbyServer'; Project = 'Lobby_Server'; Directory = 'Server/Lobby_Server' },
        @{ Name = 'GameServer'; Project = 'Game_Server'; Directory = 'Server/Game_Server' },
        @{ Name = 'Client'; Project = 'WarOfDimension'; Directory = 'Client/WarOfDimension' }
    )
}

function Get-WodExecutable([string] $Module, [string] $Configuration) {
    $entry = @(Get-WodModules | Where-Object { $_.Name -eq $Module })[0]
    return Join-Path $script:RepoRoot ('artifacts/bin/{0}/{1}/{2}.exe' -f $Configuration, $Module, $entry.Project)
}

function Wait-WodListener([System.Diagnostics.Process] $Process, [int] $Port, [string] $ExpectedAddress = '') {
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ([DateTime]::UtcNow -lt $deadline) {
        $Process.Refresh()
        if ($Process.HasExited) { throw ('프로세스 {0}가 종료되었습니다. artifacts/logs의 실행 로그를 확인하세요.' -f $Process.Id) }
        $listener = Get-NetTCPConnection -State Listen -LocalPort $Port -ErrorAction SilentlyContinue | Where-Object { $_.OwningProcess -eq $Process.Id }
        if ($listener) {
            if ($ExpectedAddress -and ($listener | Where-Object { $_.LocalAddress -ne $ExpectedAddress })) {
                throw "포트 $Port 의 listener가 $ExpectedAddress 에 바인딩되지 않았습니다. 현재 서버 소스를 다시 빌드하세요."
            }
            return
        }
        Start-Sleep -Milliseconds 200
    }
    throw ('포트 {0} 대기 시간이 초과되었습니다.' -f $Port)
}
