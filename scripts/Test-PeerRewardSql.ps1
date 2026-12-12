param()

$ErrorActionPreference = 'Stop'
$database = 'WodPeerTest_' + [guid]::NewGuid().ToString('N')
$migration = Join-Path $PSScriptRoot '../Server/Lobby_Server/sql/ApplyPeerMatchReward.sql'

function Invoke-TestSql {
    param([string] $Db, [string[]] $Statement)
    & sqlcmd -S localhost -E -C -l 5 -t 20 -b -d $Db @Statement
    if ($LASTEXITCODE -ne 0) { throw "SQL test failed in $Db" }
}

Invoke-TestSql master @('-Q', "CREATE DATABASE [$database];")
try {
    Invoke-TestSql $database @('-Q', @'
CREATE TABLE dbo.TestBalance (Player varchar(10) NOT NULL PRIMARY KEY, Token int NOT NULL);
INSERT dbo.TestBalance VALUES ('p0', 0), ('p1', 0), ('p2', 0), ('p3', 0);
'@)
    Invoke-TestSql $database @('-Q', @'
CREATE PROCEDURE dbo.SaveToken @Player varchar(10), @Token int
AS
BEGIN
    UPDATE dbo.TestBalance SET Token = Token + @Token WHERE Player = @Player;
    IF @@ROWCOUNT <> 1 RETURN 1;
    RETURN 0;
END;
'@)
    Invoke-TestSql $database @('-i', $migration)
    Invoke-TestSql $database @('-Q', @'
SET NOCOUNT ON;
DECLARE @First char(32) = '00000000000000000000000000000001';
DECLARE @Second char(32) = '00000000000000000000000000000002';
DECLARE @Outcome int;

EXEC dbo.ApplyPeerMatchReward @First, 'p0', 10, 'p1', 11, 'p2', 12, 'p3', 13, @Outcome OUTPUT;
IF @Outcome <> 2 THROW 51010, 'First reward did not commit.', 1;
EXEC dbo.ApplyPeerMatchReward @First, 'p0', 10, 'p1', 11, 'p2', 12, 'p3', 13, @Outcome OUTPUT;
IF @Outcome <> 1 OR (SELECT SUM(Token) FROM dbo.TestBalance) <> 46
    THROW 51011, 'Repeated reward changed the balance.', 1;

BEGIN TRY
    EXEC dbo.ApplyPeerMatchReward @First, 'p0', 99, 'p1', 11, 'p2', 12, 'p3', 13, @Outcome OUTPUT;
    THROW 51012, 'Different payload was accepted for the same ID.', 1;
END TRY
BEGIN CATCH
    IF ERROR_NUMBER() <> 51001 THROW;
END CATCH;

BEGIN TRY
    EXEC dbo.ApplyPeerMatchReward @First, 'p0 ', 10, 'p1', 11, 'p2', 12, 'p3', 13, @Outcome OUTPUT;
    THROW 51016, 'A different name length was accepted for the same ID.', 1;
END TRY
BEGIN CATCH
    IF ERROR_NUMBER() <> 51001 THROW;
END CATCH;

BEGIN TRY
    EXEC dbo.ApplyPeerMatchReward @Second, 'p0', 10, 'p1', 11, 'p2', 12, 'missing', 13, @Outcome OUTPUT;
    THROW 51013, 'Missing player unexpectedly succeeded.', 1;
END TRY
BEGIN CATCH
    IF ERROR_NUMBER() <> 51002 THROW;
END CATCH;
IF EXISTS (SELECT 1 FROM dbo.PeerMatchRewardReceipt WHERE ResultId = @Second) OR (SELECT SUM(Token) FROM dbo.TestBalance) <> 46
    THROW 51014, 'Failed batch left a receipt or changed a balance.', 1;

EXEC dbo.ApplyPeerMatchReward @Second, 'p0', 10, 'p1', 11, 'p2', 12, 'p3', 13, @Outcome OUTPUT;
IF @Outcome <> 2 OR (SELECT SUM(Token) FROM dbo.TestBalance) <> 92 OR (SELECT COUNT(*) FROM dbo.PeerMatchRewardReceipt) <> 2
    THROW 51015, 'Reward could not be retried after rollback.', 1;
PRINT 'Isolated SQL reward: PASS (commit, replay, amount conflict, name conflict, rollback, retry)';
'@)
} finally {
    Invoke-TestSql master @('-Q', "DROP DATABASE [$database];")
}
