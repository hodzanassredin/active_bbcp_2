MODULE CryptoFileSync__Lin;
(** Linux-делегат CryptoFileSync (amd64 и i386): open только для чтения, fdatasync, close; каталог — open, fsync, close.
	fdatasync на дескрипторе только для чтения сбрасывает страницы файла, записанные любым дескриптором (синхронизация
	файла, а не дескриптора). Полный путь — LinFiles.Locator.path и имя; UTF-8 — в буфер на стеке. *)

	IMPORT S := SYSTEM, Utf, Libc := LinLibc, Files, LinFiles, CryptoFileSync;

	TYPE
		Impl = POINTER TO RECORD (CryptoFileSync.Hook) END;

	PROCEDURE Open (loc: Files.Locator; IN name: Files.Name): INTEGER;
		VAR p: ARRAY 1024 OF CHAR; u: ARRAY 3072 OF SHORTCHAR; r, i, j: INTEGER;
	BEGIN
		IF ~(loc IS LinFiles.Locator) THEN RETURN -1 END;
		i := 0;
		WITH loc: LinFiles.Locator DO
			WHILE (loc.path[i] # 0X) & (i < LEN(p) - 1) DO p[i] := loc.path[i]; INC(i) END
		END;
		IF name # "" THEN
			IF i < LEN(p) - 1 THEN p[i] := "/"; INC(i) END;
			j := 0; WHILE (name[j] # 0X) & (i < LEN(p) - 1) DO p[i] := name[j]; INC(i); INC(j) END;
			IF name[j] # 0X THEN RETURN -1 END
		END;
		IF i >= LEN(p) - 1 THEN RETURN -1 END;
		p[i] := 0X;
		Utf.StringToUtf8(p, u, r);
		IF r # 0 THEN RETURN -1 END;
		RETURN Libc.open(u, Libc.O_RDONLY + Libc.O_CLOEXEC, {})
	END Open;

	PROCEDURE (h: Impl) File (loc: Files.Locator; IN name: Files.Name): BOOLEAN;
		VAR fd, r: INTEGER; ok: BOOLEAN;
	BEGIN
		fd := Open(loc, name);
		IF fd < 0 THEN RETURN FALSE END;
		ok := Libc.fdatasync(fd) = 0;
		r := Libc.close(fd);
		RETURN ok
	END File;

	PROCEDURE Errno (): INTEGER;
		VAR e: INTEGER;
	BEGIN
		S.GET(Libc.__errno_location(), e);
		RETURN e
	END Errno;

	PROCEDURE (h: Impl) Dir (loc: Files.Locator; OUT err: INTEGER): BOOLEAN;
		VAR fd, r: INTEGER; ok: BOOLEAN;
	BEGIN
		err := 0;
		fd := Open(loc, "");
		IF fd < 0 THEN err := Errno(); IF err = 0 THEN err := -1 END; RETURN FALSE END;
		ok := Libc.fsync(fd) = 0;
		IF ~ok THEN err := Errno() END;
		r := Libc.close(fd);
		RETURN ok
	END Dir;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); CryptoFileSync.Set(h)
	END Init;

BEGIN
	Init
END CryptoFileSync__Lin.
