MODULE WebOs__Win;
(** Windows-делегат WebOs (ADR 0085): файлы — CreateFileW, ReadFile, SetFilePointerEx, GetFileAttributesExW (синхронно,
	без порта завершения), время — GetSystemTimeAsFileTime, TCP_NODELAY — WinSock. Путь UTF-8 переводится в UTF-16;
	дескриптор — значение HANDLE (32 значащих бита). *)

	IMPORT S := SYSTEM, A := WinApi, W := WinNative, K := WinSock, WebOs;

	CONST
		utf8 = 65001;
		maxPath = 2048;
		attrDirectory = 10H;
		openExisting = 3;
		invalidHandle = -1;

	TYPE
		Impl = POINTER TO RECORD (WebOs.Hook) END;
		(* WIN32_FILE_ATTRIBUTE_DATA, 36 байт *)
		AttrData = RECORD [align8]
			attrs: INTEGER; cLo, cHi, aLo, aHi, wLo, wHi: INTEGER; sizeHi, sizeLo: INTEGER
		END;

	VAR
		k32, epochDiff: LONGINT;	(* 2^32 и секунды между 1601 и 1970 (литералы шире 32 бит компилятор не берёт) *)

	PROCEDURE Wide (IN path: ARRAY OF SHORTCHAR; VAR w: ARRAY OF CHAR): BOOLEAN;
		VAR n: INTEGER;
	BEGIN
		n := A.MultiByteToWideChar(utf8, 0, S.ADR(path), -1, S.ADR(w), LEN(w));
		RETURN n > 0
	END Wide;

	PROCEDURE Unsigned (x: INTEGER): LONGINT;
	BEGIN
		IF x < 0 THEN RETURN LONG(x) + k32 ELSE RETURN LONG(x) END
	END Unsigned;

	PROCEDURE (h: Impl) Time (): LONGINT;
		VAR ft: LONGINT;
	BEGIN
		W.GetSystemTimeAsFileTime(ft);
		RETURN ft DIV 10000000 - epochDiff
	END Time;

	PROCEDURE (h: Impl) NoDelay (fd: INTEGER);
		VAR one, res: INTEGER;
	BEGIN
		one := 1;
		res := K.setsockopt(fd, K.IPPROTO_TCP, K.TCP_NODELAY, S.ADR(one), 4)
	END NoDelay;

	PROCEDURE (h: Impl) Stat (IN path: ARRAY OF SHORTCHAR; OUT kind: INTEGER; OUT size, mtime: LONGINT);
		VAR w: ARRAY maxPath OF CHAR; d: AttrData; ft: LONGINT;
	BEGIN
		kind := WebOs.kindNone; size := 0; mtime := 0;
		IF ~Wide(path, w) THEN RETURN END;
		IF W.GetFileAttributesExW(S.ADR(w), 0, S.ADR(d)) = 0 THEN RETURN END;
		IF ODD(d.attrs DIV attrDirectory) THEN kind := WebOs.kindDir ELSE kind := WebOs.kindFile END;
		size := Unsigned(d.sizeHi) * k32 + Unsigned(d.sizeLo);
		ft := Unsigned(d.wHi) * k32 + Unsigned(d.wLo);
		mtime := ft DIV 10000000 - epochDiff
	END Stat;

	PROCEDURE (h: Impl) Open (IN path: ARRAY OF SHORTCHAR): INTEGER;
		VAR w: ARRAY maxPath OF CHAR; f: S.ADDRESS;
	BEGIN
		IF ~Wide(path, w) THEN RETURN -1 END;
		f := W.CreateFileW(S.ADR(w), W.GENERIC_READ, W.FILE_SHARE_ALL, 0, openExisting, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF f = invalidHandle THEN RETURN -1 END;
		RETURN S.VAL(INTEGER, f)
	END Open;

	PROCEDURE (h: Impl) Seek (fd: INTEGER; pos: LONGINT): BOOLEAN;
	BEGIN
		RETURN W.SetFilePointerEx(fd, pos, 0, 0) # 0
	END Seek;

	PROCEDURE (h: Impl) Read (fd: INTEGER; a: S.ADDRESS; max: INTEGER): INTEGER;
		VAR got: INTEGER;
	BEGIN
		got := 0;
		IF (W.ReadFile(fd, a, max, got, 0) = 0) OR (got < 0) THEN RETURN 0 END;
		RETURN got
	END Read;

	PROCEDURE (h: Impl) Close (fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		r := W.CloseHandle(fd)
	END Close;

	PROCEDURE (h: Impl) MakeDir (IN path: ARRAY OF SHORTCHAR);
		VAR w: ARRAY maxPath OF CHAR; r: INTEGER;
	BEGIN
		IF Wide(path, w) THEN r := W.CreateDirectoryW(S.ADR(w), 0) END
	END MakeDir;

	PROCEDURE (h: Impl) Create (IN path: ARRAY OF SHORTCHAR): INTEGER;
		VAR w: ARRAY maxPath OF CHAR; f: S.ADDRESS;
	BEGIN
		IF ~Wide(path, w) THEN RETURN -1 END;
		f := W.CreateFileW(S.ADR(w), W.GENERIC_WRITE, W.FILE_SHARE_ALL, 0, W.CREATE_ALWAYS, W.FILE_ATTRIBUTE_NORMAL, 0);
		IF f = invalidHandle THEN RETURN -1 END;
		RETURN S.VAL(INTEGER, f)
	END Create;

	PROCEDURE (h: Impl) Write (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR put: INTEGER;
	BEGIN
		put := 0;
		IF (W.WriteFile(fd, a, n, put, 0) = 0) OR (put < 0) THEN RETURN 0 END;
		RETURN put
	END Write;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		k32 := LONG(65536) * 65536; epochDiff := LONG(1164447360) * 10;
		NEW(h); WebOs.Set(h)
	END Init;

BEGIN
	Init
END WebOs__Win.
