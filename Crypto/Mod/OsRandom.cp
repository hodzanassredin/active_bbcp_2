MODULE CryptoOsRandom;
(**
	Энтропия операционной системы для ключей и ГСЧ.

	Читает /dev/urandom через LinLibc: дескриптор открывается один раз и живёт до конца процесса, поэтому исчерпание
	дескрипторов (сервер с очень многими соединениями) не отнимает у ключей энтропию; прежний путь — fopen на каждый
	вызов — при нехватке дескрипторов возвращал FALSE, а вызывающий код (NewRand) молча подставлял предсказуемый ГСЧ. Возвращает FALSE, только если
	источник недоступен или прочитано меньше запрошенного; вызывающий
	код обязан в этом случае отказаться от работы с ключом, а не
	подставлять предсказуемые байты.

	Модуль Linux-специфичен: Crypto собирается только для Linux amd64
	(в Windows-сборку подсистема не входит).
*)

	IMPORT SYSTEM, Libc := LinLibc, AO := CryptoAosCompat;

	CONST
		Urandom = "/dev/urandom";

	VAR
		fd : INTEGER;	(* -1 — ещё не открыт *)

	(* Чтение из постоянного дескриптора; TRUE, если получено ровно len байт. *)
	PROCEDURE ReadFd (VAR buf : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE) : BOOLEAN;
		VAR done : AO.SIZE; got : Libc.ssize_t; tries : INTEGER;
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

	PROCEDURE Fill* (VAR buf : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE) : BOOLEAN;
		VAR
			f : Libc.PtrFILE;
			got : Libc.size_t;
			ok : BOOLEAN;
	BEGIN
		ok := FALSE;
		IF len = 0 THEN
			RETURN TRUE
		END;
		IF (ofs < 0) OR (len < 0) OR (ofs + len > LEN(buf)) THEN
			RETURN FALSE
		END;
		IF ReadFd(buf, ofs, len) THEN
			RETURN TRUE
		END;
		f := Libc.fopen(Urandom, "rb");
		IF f # Libc.NULL THEN
			got := Libc.fread(SYSTEM.ADR(buf[ofs]), 1, len, f);
			IF got = len THEN
				ok := TRUE
			END;
			ok := (Libc.fclose(f) = 0) & ok
		END;
		RETURN ok
	END Fill;

BEGIN
	fd := -1
END CryptoOsRandom.
