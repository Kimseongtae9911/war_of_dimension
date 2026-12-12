param(
    [ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug',
    [switch] $ServersOnly,
    [switch] $Database,
    [switch] $SoloTest,
    [switch] $LoopbackOnly
)
. "$PSScriptRoot/Development.ps1"
$runtimeRoot = Join-Path $script:RepoRoot '.runtime'
$statePath = Join-Path $runtimeRoot 'processes.json'
if (Test-Path -LiteralPath $statePath) { throw '기존 실행 기록이 있습니다. 먼저 scripts/Stop-Local.ps1을 실행하세요.' }
$lobbyPort = if ($env:WOD_LOBBY_PORT) { [int]$env:WOD_LOBBY_PORT } else { 8910 }
$gamePort = if ($env:WOD_GAME_PORT) { [int]$env:WOD_GAME_PORT } else { 8911 }
$peerPort = if ($env:WOD_PEER_PORT) { [int]$env:WOD_PEER_PORT } else { 8912 }
$matchPort = if ($env:WOD_MATCH_PORT) { [int]$env:WOD_MATCH_PORT } else { 8913 }
$ports = @($lobbyPort, $gamePort, $peerPort)
if (-not $SoloTest) { $ports += $matchPort }
foreach ($port in $ports) {
    if (Get-NetTCPConnection -State Listen -LocalPort $port -ErrorAction SilentlyContinue) { throw "포트 $port 를 다른 프로세스가 사용 중입니다." }
}
[System.IO.Directory]::CreateDirectory($runtimeRoot) | Out-Null
[System.IO.Directory]::CreateDirectory((Join-Path $script:RepoRoot 'artifacts/logs')) | Out-Null
$started = [System.Collections.Generic.List[object]]::new()
$previousLoopback = $env:WOD_LOOPBACK_ONLY
try {
    if ($LoopbackOnly -or $SoloTest) { $env:WOD_LOOPBACK_ONLY = '1' }
    $expectedAddress = if ($env:WOD_LOOPBACK_ONLY -eq '1') { '127.0.0.1' } else { '' }
    if (-not $SoloTest) {
        $matchPin = Get-WodLocalPeerPin MatchServer
        $lobbyPin = Get-WodLocalPeerPin LobbyServer
        $gamePin = Get-WodLocalPeerPin GameServer
        $matchKey = "4:$matchPort"
        $lobbyKey = "1:$lobbyPort"
        $gameKey = "2:$gamePort"
        $public = if ($env:WOD_PEER_PUBLIC_ADDRESS) { $env:WOD_PEER_PUBLIC_ADDRESS } else { '127.0.0.1' }
        $profiles = @{
            MatchServer = @{ WOD_PEER_INSTANCE="$matchPort"; WOD_PEER_CERT_SHA256=$matchPin; WOD_PEER_PUBLIC_ADDRESS=''; WOD_PEER_LISTEN="127.0.0.1:$matchPort"; WOD_PEER_TARGETS=''; WOD_PEER_ALLOWED="$lobbyKey@$lobbyPin,$gameKey@$gamePin" }
            LobbyServer = @{ WOD_PEER_INSTANCE="$lobbyPort"; WOD_PEER_CERT_SHA256=$lobbyPin; WOD_PEER_PUBLIC_ADDRESS=$public; WOD_PEER_LISTEN="127.0.0.1:$peerPort"; WOD_PEER_TARGETS="$matchKey@127.0.0.1:$matchPort"; WOD_PEER_ALLOWED="$matchKey@$matchPin,$gameKey@$gamePin" }
            GameServer = @{ WOD_PEER_INSTANCE="$gamePort"; WOD_PEER_CERT_SHA256=$gamePin; WOD_PEER_PUBLIC_ADDRESS=$public; WOD_PEER_LISTEN=''; WOD_PEER_TARGETS="$matchKey@127.0.0.1:$matchPort,$lobbyKey@127.0.0.1:$peerPort"; WOD_PEER_ALLOWED="$matchKey@$matchPin,$lobbyKey@$lobbyPin" }
        }
    }

    foreach ($entry in Get-WodModules) {
        if ($SoloTest -and $entry.Name -eq 'MatchServer') { continue }
        if ($ServersOnly -and $entry.Name -eq 'Client') { continue }
        $executable = Get-WodExecutable $entry.Name $Configuration
        if (-not (Test-Path -LiteralPath $executable)) { throw "실행 파일이 없습니다. scripts/Build.ps1 -Configuration $Configuration 을 실행하세요." }
        $launch = @{ FilePath = $executable; WorkingDirectory = (Join-Path $script:RepoRoot $entry.Directory); PassThru = $true; WindowStyle = 'Hidden' }
        # 클라이언트는 사용자가 직접 조작하는 게임 창이며 서버만 백그라운드로 실행한다.
        if ($entry.Name -eq 'Client') { $launch.WindowStyle = 'Normal' }
        if ($entry.Name -ne 'Client') {
            $launch.Environment = if ($SoloTest) { @{ WOD_MATCH_LEGACY='1'; WOD_PEER_LOCAL='1'; WOD_LOOPBACK_ONLY='1' } } else { $profiles[$entry.Name] }
            if (-not $SoloTest) { $launch.Environment.WOD_MATCH_LEGACY = '0' }
            $launch.RedirectStandardOutput = Join-Path $script:RepoRoot "artifacts/logs/run-$($entry.Name).out.log"
            $launch.RedirectStandardError = Join-Path $script:RepoRoot "artifacts/logs/run-$($entry.Name).err.log"
        }
        $oldMode = $env:WOD_DB_MODE
        $oldConfig = $env:WOD_DB_CONFIG
        try {
            if ($entry.Name -in @('LobbyServer','GameServer')) {
                $env:WOD_DB_MODE = if ($Database) { 'odbc' } else { 'disabled' }
            }
            if ($entry.Name -eq 'LobbyServer') {
                if ($Database -and -not $env:WOD_DB_CONNECTION -and -not $env:WOD_DB_CONFIG) {
                    $env:WOD_DB_CONFIG = Join-Path $script:RepoRoot '.runtime/database.connection.txt'
                    if (-not (Test-Path -LiteralPath $env:WOD_DB_CONFIG)) { throw '먼저 scripts/Initialize-LocalDatabase.ps1을 실행하세요.' }
                }
            }
            $process = Start-Process @launch
        } finally {
            $env:WOD_DB_MODE = $oldMode
            $env:WOD_DB_CONFIG = $oldConfig
        }
        $started.Add(@{ Module = $entry.Name; ProcessId = $process.Id; Executable = $executable; StartTimeUtc = $process.StartTime.ToUniversalTime().ToString('O') })
        if ($entry.Name -eq 'MatchServer') { Wait-WodListener $process $matchPort -ExpectedAddress '127.0.0.1' }
        if ($entry.Name -eq 'LobbyServer') { Wait-WodListener $process $lobbyPort -ExpectedAddress $expectedAddress }
        if ($entry.Name -eq 'GameServer') {
            Wait-WodListener $process $gamePort -ExpectedAddress $expectedAddress
            $deadline = [DateTime]::UtcNow.AddSeconds(15)
            $lobbyLog = Join-Path $script:RepoRoot 'artifacts/logs/run-LobbyServer.err.log'
            $ready = $false
            while (-not $process.HasExited -and [DateTime]::UtcNow -lt $deadline) {
                $gameReady = Select-String -LiteralPath $lobbyLog -Pattern "Peer ready game=$gamePort$" -Quiet
                $matchReady = $SoloTest -or (Select-String -LiteralPath $lobbyLog -Pattern "Peer ready match=$matchPort$" -Quiet)
                if ($gameReady -and $matchReady) { $ready = $true; break }
                Start-Sleep -Milliseconds 100
            }
            if (-not $ready) { throw '로비가 게임 서버의 준비 메시지를 받지 못했습니다.' }
        }
        Write-Host "시작 완료: $($entry.Name) (PID $($process.Id))"
    }
    $started.ToArray() | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $statePath -Encoding utf8
} catch {
    foreach ($record in $started) { Get-Process -Id $record.ProcessId -ErrorAction SilentlyContinue | Stop-Process -ErrorAction SilentlyContinue }
    throw
} finally {
    $env:WOD_LOOPBACK_ONLY = $previousLoopback
}
