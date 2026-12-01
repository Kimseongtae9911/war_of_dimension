param(
    [ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug',
    [switch] $ServersOnly,
    [switch] $LoopbackOnly
)
. "$PSScriptRoot/Development.ps1"
$runtimeRoot = Join-Path $script:RepoRoot '.runtime'
$statePath = Join-Path $runtimeRoot 'processes.json'
if (Test-Path -LiteralPath $statePath) { throw '기존 실행 기록이 있습니다. 먼저 scripts/Stop-Local.ps1을 실행하세요.' }
$lobbyPort = if ($env:WOD_LOBBY_PORT) { [int]$env:WOD_LOBBY_PORT } else { 8910 }
$gamePort = if ($env:WOD_GAME_PORT) { [int]$env:WOD_GAME_PORT } else { 8911 }
$peerPort = if ($env:WOD_PEER_PORT) { [int]$env:WOD_PEER_PORT } else { 8912 }
foreach ($port in @($lobbyPort, $gamePort, $peerPort)) {
    if (Get-NetTCPConnection -State Listen -LocalPort $port -ErrorAction SilentlyContinue) { throw "포트 $port 를 다른 프로세스가 사용 중입니다." }
}
[System.IO.Directory]::CreateDirectory($runtimeRoot) | Out-Null
[System.IO.Directory]::CreateDirectory((Join-Path $script:RepoRoot 'artifacts/logs')) | Out-Null
$started = [System.Collections.Generic.List[object]]::new()
$previousLoopback = $env:WOD_LOOPBACK_ONLY
try {
    if ($LoopbackOnly) { $env:WOD_LOOPBACK_ONLY = '1' }
    $expectedAddress = if ($env:WOD_LOOPBACK_ONLY -eq '1') { '127.0.0.1' } else { '' }
    foreach ($entry in Get-WodModules) {
        if ($ServersOnly -and $entry.Name -eq 'Client') { continue }
        $executable = Get-WodExecutable $entry.Name $Configuration
        if (-not (Test-Path -LiteralPath $executable)) { throw "실행 파일이 없습니다. scripts/Build.ps1 -Configuration $Configuration 을 실행하세요." }
        $launch = @{ FilePath = $executable; WorkingDirectory = (Join-Path $script:RepoRoot $entry.Directory); PassThru = $true; WindowStyle = 'Hidden' }
        # 클라이언트는 사용자가 직접 조작하는 게임 창이며 서버만 백그라운드로 실행한다.
        if ($entry.Name -eq 'Client') { $launch.WindowStyle = 'Normal' }
        if ($entry.Name -ne 'Client') {
            $launch.RedirectStandardOutput = Join-Path $script:RepoRoot "artifacts/logs/run-$($entry.Name).out.log"
            $launch.RedirectStandardError = Join-Path $script:RepoRoot "artifacts/logs/run-$($entry.Name).err.log"
        }
        $process = Start-Process @launch
        $started.Add(@{ Module = $entry.Name; ProcessId = $process.Id; Executable = $executable; StartTimeUtc = $process.StartTime.ToUniversalTime().ToString('O') })
        if ($entry.Name -eq 'LobbyServer') { Wait-WodListener $process $lobbyPort -ExpectedAddress $expectedAddress }
        if ($entry.Name -eq 'GameServer') {
            Wait-WodListener $process $gamePort -ExpectedAddress $expectedAddress
            $deadline = [DateTime]::UtcNow.AddSeconds(15)
            $lobbyLog = Join-Path $script:RepoRoot 'artifacts/logs/run-LobbyServer.err.log'
            $ready = $false
            while (-not $process.HasExited -and [DateTime]::UtcNow -lt $deadline) {
                if (Select-String -LiteralPath $lobbyLog -Pattern "Peer ready game=$gamePort$" -Quiet) { $ready = $true; break }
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
