MODULE WebOs__Lin;
(** Linux-делегат WebOs для i386 (ADR 0085): time, setsockopt, __xstat64, open, lseek64, read, close.
	Вариант amd64 — Web/Mod64Active/Os__Lin.cp: там time_t и off_t — LONGINT и есть stat; здесь time_t — INTEGER,
	а stat в LinLibc нет — размер файла и время берутся из stat64_t через __xstat64 (версия _STAT_VER_LINUX),
	как в LinFiles64. Остальные вызовы те же. *)

	IMPORT S := SYSTEM, Libc := LinLibc, Net := LinNet, WebOs;

	TYPE
		Impl = POINTER TO RECORD (WebOs.Hook) END;

	PROCEDURE (h: Impl) Time (): LONGINT;
		VAR t: Libc.time_t;
	BEGIN
		t := 0;
		RETURN Libc.time(t)
	END Time;

	PROCEDURE (h: Impl) NoDelay (fd: INTEGER);
		VAR one, res: INTEGER;
	BEGIN
		one := 1;
		res := Net.setsockopt(fd, Net.IPPROTO_TCP, S.VAL(Net.intFlags, 1), S.ADR(one), 4)	(* TCP_NODELAY = 1 *)
	END NoDelay;

	PROCEDURE (h: Impl) Stat (IN path: ARRAY OF SHORTCHAR; OUT kind: INTEGER; OUT size, mtime: LONGINT);
		VAR st: Libc.stat64_t; mode: INTEGER;
	BEGIN
		kind := WebOs.kindNone; size := 0; mtime := 0;
		IF Libc.__xstat64(Libc._STAT_VER_LINUX, S.VAL(Libc.PtrSTR, S.ADR(path)), st) # 0 THEN RETURN END;
		mode := S.VAL(INTEGER, st.st_mode) MOD 65536;
		IF mode DIV 4096 MOD 16 = 4 THEN kind := WebOs.kindDir
		ELSIF mode DIV 4096 MOD 16 = 8 THEN kind := WebOs.kindFile END;
		size := st.st_size; mtime := st.st_mtim.tv_sec
	END Stat;

	PROCEDURE (h: Impl) Open (IN path: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN Libc.open(S.VAL(Libc.PtrSTR, S.ADR(path)), Libc.O_RDONLY, S.VAL(Libc.mode_t, 0))
	END Open;

	PROCEDURE (h: Impl) Seek (fd: INTEGER; pos: LONGINT): BOOLEAN;
	BEGIN
		RETURN Libc.lseek64(fd, pos, 0) >= 0
	END Seek;

	PROCEDURE (h: Impl) Read (fd: INTEGER; a: S.ADDRESS; max: INTEGER): INTEGER;
		VAR r: LONGINT;
	BEGIN
		r := Libc.read(fd, a, max);
		IF r > 0 THEN RETURN SHORT(r) ELSE RETURN 0 END
	END Read;

	PROCEDURE (h: Impl) Close (fd: INTEGER);
		VAR res: INTEGER;
	BEGIN
		res := Libc.close(fd)
	END Close;

	PROCEDURE (h: Impl) MakeDir (IN path: ARRAY OF SHORTCHAR);
		VAR res: INTEGER;
	BEGIN
		res := Libc.mkdir(S.VAL(Libc.PtrSTR, S.ADR(path)), S.VAL(Libc.mode_t, 1EDH))	(* 0755 *)
	END MakeDir;

	PROCEDURE (h: Impl) Create (IN path: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN Libc.open(S.VAL(Libc.PtrSTR, S.ADR(path)), Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, S.VAL(Libc.mode_t, 1A4H))	(* 0644 *)
	END Create;

	PROCEDURE (h: Impl) Write (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR w: LONGINT;
	BEGIN
		w := Libc.write(fd, a, n);
		IF w > 0 THEN RETURN SHORT(w) ELSE RETURN 0 END
	END Write;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); WebOs.Set(h)
	END Init;

BEGIN
	Init
END WebOs__Lin.
