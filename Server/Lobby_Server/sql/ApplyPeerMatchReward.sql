IF OBJECT_ID(N'dbo.PeerMatchRewardReceipt', N'U') IS NULL
BEGIN
    CREATE TABLE dbo.PeerMatchRewardReceipt (
        ResultId char(32) COLLATE Latin1_General_100_BIN2 NOT NULL PRIMARY KEY,
        Name0 varchar(10) COLLATE Latin1_General_100_BIN2 NOT NULL, Token0 int NOT NULL,
        Name1 varchar(10) COLLATE Latin1_General_100_BIN2 NOT NULL, Token1 int NOT NULL,
        Name2 varchar(10) COLLATE Latin1_General_100_BIN2 NOT NULL, Token2 int NOT NULL,
        Name3 varchar(10) COLLATE Latin1_General_100_BIN2 NOT NULL, Token3 int NOT NULL
    );
END;
GO

CREATE OR ALTER PROCEDURE dbo.ApplyPeerMatchReward
    @ResultId char(32),
    @Name0 varchar(10), @Token0 int,
    @Name1 varchar(10), @Token1 int,
    @Name2 varchar(10), @Token2 int,
    @Name3 varchar(10), @Token3 int,
    @Outcome int OUTPUT
AS
BEGIN
    SET NOCOUNT ON;
    SET XACT_ABORT ON;
    SET @Outcome = 0;

    BEGIN TRY
        BEGIN TRANSACTION;

        IF EXISTS (SELECT 1 FROM dbo.PeerMatchRewardReceipt WITH (UPDLOCK, HOLDLOCK) WHERE ResultId = @ResultId)
        BEGIN
            IF NOT EXISTS (
                SELECT 1 FROM dbo.PeerMatchRewardReceipt
                WHERE ResultId = @ResultId AND Name0 = @Name0 AND DATALENGTH(Name0) = DATALENGTH(@Name0) AND Token0 = @Token0
                    AND Name1 = @Name1 AND DATALENGTH(Name1) = DATALENGTH(@Name1) AND Token1 = @Token1 AND Name2 = @Name2 AND DATALENGTH(Name2) = DATALENGTH(@Name2) AND Token2 = @Token2
                    AND Name3 = @Name3 AND DATALENGTH(Name3) = DATALENGTH(@Name3) AND Token3 = @Token3
            )
                THROW 51001, 'Peer match reward ID has a different payload.', 1;

            COMMIT TRANSACTION;
            SET @Outcome = 1;
            RETURN;
        END;

        DECLARE @Status int;
        EXEC @Status = dbo.SaveToken @Name0, @Token0;
        IF @Status <> 0 THROW 51002, 'SaveToken failed for slot 0.', 1;
        EXEC @Status = dbo.SaveToken @Name1, @Token1;
        IF @Status <> 0 THROW 51002, 'SaveToken failed for slot 1.', 1;
        EXEC @Status = dbo.SaveToken @Name2, @Token2;
        IF @Status <> 0 THROW 51002, 'SaveToken failed for slot 2.', 1;
        EXEC @Status = dbo.SaveToken @Name3, @Token3;
        IF @Status <> 0 THROW 51002, 'SaveToken failed for slot 3.', 1;

        INSERT dbo.PeerMatchRewardReceipt VALUES (@ResultId, @Name0, @Token0, @Name1, @Token1, @Name2, @Token2, @Name3, @Token3);
        COMMIT TRANSACTION;
        SET @Outcome = 2;
    END TRY
    BEGIN CATCH
        IF XACT_STATE() <> 0 ROLLBACK TRANSACTION;
        THROW;
    END CATCH;
END;
GO
