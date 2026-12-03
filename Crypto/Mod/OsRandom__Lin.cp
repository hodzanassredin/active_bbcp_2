MODULE CryptoOsRandom__Lin;
(** Linux-делегат CryptoOsRandom: /dev/urandom через LinLibc. Дескриптор открывается один раз и живёт до конца
	процесса: исчерпание дескрипторов (сервер с очень многими соединениями) не отнимает у ключей энтропию. Если
	дескриптор не открылся, пробуется fopen/fread. *)

	IMPORT SYSTEM, Libc := LinLibc, AO := CryptoAosCompat, CryptoOsRandom;

	CONST
		Urandom = "/dev/urandom";

	TYPE
		Impl = POINTER TO RECORD (CryptoOsRandom.Hook) END;

	VAR
		fd: INTEGER;	(* -1 — ещё не открыт *)

	PROCEDURE ReadFd (VAR buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE): BOOLEAN;
		VAR done: AO.SIZE; got: Libc.ssize_t; tries: INTEGER;
	BEGIN
		IF fd < 0 THEN
			fd := Libc.open(Urandom, Libc.O_RDONLY + Libc.O_CLOEXEC, {})
		END;
		IF fd < 0 THEN RETURN FALSE END;
		done := 0; tries := 0;
		WHILE (done < len) & (tries < 16) DO
			got := Libc.read(fd, SYSTEM.ADR(buf[ofs + done]), len - done);
			IF got > 0 THEN INC(done, SHORT(got)) ELSE INC(tries) END
		END;
		RETURN done = len
	END ReadFd;

	PROCEDURE (h: Impl) Fill (VAR buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE): BOOLEAN;
		VAR f: Libc.PtrFILE; got: Libc.size_t; ok: BOOLEAN;
	BEGIN
		ok := FALSE;
		IF ReadFd(buf, ofs, len) THEN RETURN TRUE END;
		f := Libc.fopen(Urandom, "rb");
		IF f # Libc.NULL THEN
			got := Libc.fread(SYSTEM.ADR(buf[ofs]), 1, len, f);
			IF got = len THEN ok := TRUE END;
			ok := (Libc.fclose(f) = 0) & ok
		END;
		RETURN ok
	END Fill;

	PROCEDURE Init;
		VAR h: Impl;
	BEGIN
		NEW(h); CryptoOsRandom.Set(h)
	END Init;

BEGIN
	fd := -1;
	Init
END CryptoOsRandom__Lin.
