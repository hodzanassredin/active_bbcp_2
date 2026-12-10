MODULE CryptoFileSync__Win;
(** Windows-делегат CryptoFileSync: CreateFileW на запись (OPEN_EXISTING, общий доступ на чтение, запись и удаление),
	FlushFileBuffers, CloseHandle. Полный путь — WinFiles.Locator.path и имя, в буфер на стеке. Каталог — CreateFileW(GENERIC_WRITE,
	FILE_FLAG_BACKUP_SEMANTICS: без флага каталог не открывается), FlushFileBuffers (NTFS сбрасывает метаданные
	каталога), CloseHandle; отказ — FALSE и GetLastError в err. *)

	IMPORT S := SYSTEM, W := WinApi, Files, WinFiles, CryptoFileSync;

	TYPE
		Impl = POINTER TO RECORD (CryptoFileSync.Hook) END;

	PROCEDURE Path (loc: Files.Locator; IN name: Files.Name; OUT p: ARRAY OF CHAR): BOOLEAN;
		(* p := путь loc и, если name # "", "\" name; FALSE — не WinFiles.Locator или путь длиннее p *)
		VAR i, j: INTEGER;
	BEGIN
		p[0] := 0X;
		IF ~(loc IS WinFiles.Locator) THEN RETURN FALSE END;
		i := 0;
		WITH loc: WinFiles.Locator DO
			WHILE (loc.path[i] # 0X) & (i < LEN(p) - 1) DO p[i] := loc.path[i]; INC(i) END
		END;
		IF name # "" THEN
			IF i < LEN(p) - 1 THEN p[i] := "\"; INC(i) END;
			j := 0; WHILE (name[j] # 0X) & (i < LEN(p) - 1) DO p[i] := name[j]; INC(i); INC(j) END;
			IF name[j] # 0X THEN RETURN FALSE END
		END;
		IF i >= LEN(p) - 1 THEN RETURN FALSE END;
		p[i] := 0X;
		RETURN TRUE
	END Path;

	PROCEDURE Flush (IN p: ARRAY OF CHAR; flags: SET; OUT err: INTEGER): BOOLEAN;
		VAR f: W.HANDLE; ok: BOOLEAN; r: INTEGER;
	BEGIN
		err := 0;
		f := W.CreateFileW(p, W.GENERIC_WRITE, W.FILE_SHARE_READ + W.FILE_SHARE_WRITE + W.FILE_SHARE_DELETE, NIL,
			W.OPEN_EXISTING, flags, 0);
		IF S.VAL(S.ADDRESS, f) = W.INVALID_HANDLE_VALUE THEN err := W.GetLastError(); RETURN FALSE END;
		ok := W.FlushFileBuffers(f) # 0;
		IF ~ok THEN err := W.GetLastError() END;
		r := W.CloseHandle(f);
		RETURN ok
	END Flush;

	PROCEDURE (h: Impl) File (loc: Files.Locator; IN name: Files.Name): BOOLEAN;
		VAR p: ARRAY 1024 OF CHAR; err: INTEGER;
	BEGIN
		RETURN (name # "") & Path(loc, name, p) & Flush(p, W.FILE_ATTRIBUTE_NORMAL, err)
	END File;

	PROCEDURE (h: Impl) Dir (loc: Files.Locator; OUT err: INTEGER): BOOLEAN;
		VAR p: ARRAY 1024 OF CHAR;
	BEGIN
		err := 0;
		RETURN Path(loc, "", p) & Flush(p, W.FILE_FLAG_BACKUP_SEMANTICS, err)
	END Dir;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); CryptoFileSync.Set(h)
	END Init;

BEGIN
	Init
END CryptoFileSync__Win.
