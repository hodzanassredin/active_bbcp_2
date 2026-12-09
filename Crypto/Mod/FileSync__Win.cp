MODULE CryptoFileSync__Win;
(** Windows-делегат CryptoFileSync: CreateFileW на запись (OPEN_EXISTING, общий доступ на чтение, запись и удаление),
	FlushFileBuffers, CloseHandle. Полный путь — WinFiles.Locator.path и имя. Каталог не сбрасывается: на Windows его
	нельзя открыть как файл без FILE_FLAG_BACKUP_SEMANTICS, а FlushFileBuffers для каталога не определён. *)

	IMPORT S := SYSTEM, W := WinApi, Files, WinFiles, CryptoFileSync;

	TYPE
		Impl = POINTER TO RECORD (CryptoFileSync.Hook) END;

	PROCEDURE (h: Impl) File (loc: Files.Locator; IN name: Files.Name): BOOLEAN;
		VAR p: ARRAY 1024 OF CHAR; f: W.HANDLE; ok: BOOLEAN; r, i, j: INTEGER;
	BEGIN
		IF ~(loc IS WinFiles.Locator) THEN RETURN FALSE END;
		i := 0;
		WITH loc: WinFiles.Locator DO
			WHILE (loc.path[i] # 0X) & (i < LEN(p) - 1) DO p[i] := loc.path[i]; INC(i) END
		END;
		IF i < LEN(p) - 1 THEN p[i] := "\"; INC(i) END;
		j := 0; WHILE (name[j] # 0X) & (i < LEN(p) - 1) DO p[i] := name[j]; INC(i); INC(j) END;
		IF (name[j] # 0X) OR (i >= LEN(p) - 1) THEN RETURN FALSE END;
		p[i] := 0X;
		f := W.CreateFileW(p, W.GENERIC_WRITE, W.FILE_SHARE_READ + W.FILE_SHARE_WRITE + W.FILE_SHARE_DELETE, NIL,
			W.OPEN_EXISTING, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF S.VAL(S.ADDRESS, f) = W.INVALID_HANDLE_VALUE THEN RETURN FALSE END;
		ok := W.FlushFileBuffers(f) # 0;
		r := W.CloseHandle(f);
		RETURN ok
	END File;

	PROCEDURE (h: Impl) Dir (loc: Files.Locator);
	END Dir;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); CryptoFileSync.Set(h)
	END Init;

BEGIN
	Init
END CryptoFileSync__Win.
