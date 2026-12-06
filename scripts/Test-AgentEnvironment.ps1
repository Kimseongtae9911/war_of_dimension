param([switch] $StaticOnly)
. "$PSScriptRoot/Development.ps1"
foreach ($path in @('AGENTS.md', 'CLAUDE.md', 'GEMINI.md', 'docs/INDEX.md', 'docs/guides/INDEX.md', '.agents/skills/archify/SKILL.md')) {
    if (-not (Test-Path -LiteralPath (Join-Path $script:RepoRoot $path))) { throw "필수 파일이 없습니다: $path" }
}
& "$PSScriptRoot/New-CompilationDatabase.ps1"
$database = @(Get-Content -LiteralPath (Join-Path $script:RepoRoot 'compile_commands.json') -Raw | ConvertFrom-Json)
if ($database.Count -eq 0) { throw 'Compilation database가 비어 있습니다.' }
foreach ($entry in $database) {
    if (-not (Test-Path -LiteralPath $entry.file)) { throw "소스 경로가 없습니다: $($entry.file)" }
}
Write-Host "에이전트 설정 정적 검증: PASS ($($database.Count)개 소스)"
if (-not $StaticOnly) {
    Get-Command node -ErrorAction Stop | Out-Null
    & node (Join-Path $script:RepoRoot '.agents/skills/archify/bin/archify.mjs') doctor
    if ($LASTEXITCODE -ne 0) { throw 'Archify 환경 점검 실패' }
}
