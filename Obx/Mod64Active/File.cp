MODULE ObxFile;
(** Чтение и запись файлов данных примеров Obx (карты, графы, здания) через ActorVOs: Linux и Windows (ADR 0085).
	Дескриптор ОС с позицией; чтение всегда с начала файла подряд. *)

	IMPORT S := SYSTEM, Os := ActorVOs;

	TYPE
		File* = POINTER TO RECORD
			fd: INTEGER;
			pos: LONGINT
		END;

	PROCEDURE Wrap (fd: INTEGER): File;
		VAR f: File;
	BEGIN
		IF fd < 0 THEN RETURN NIL END;
		NEW(f); f.fd := fd; f.pos := 0;
		RETURN f
	END Wrap;

	PROCEDURE OpenRead* (IN path: ARRAY OF CHAR): File;
	(** Файл на чтение; NIL — нет файла. *)
	BEGIN
		RETURN Wrap(Os.hook.FOpenRead(path))
	END OpenRead;

	PROCEDURE OpenUp* (IN path: ARRAY OF CHAR): File;
	(** Путь от каталога процесса, затем от корня репозитория на два каталога выше (процесс идёт из .work/BB64LIN,
		build/BB32LIN или build/BB64WIN); NIL — нет файла. *)
		VAR f: File; q: ARRAY 1100 OF CHAR;
	BEGIN
		f := OpenRead(path);
		IF f = NIL THEN q := "../../" + path; f := OpenRead(q) END;
		RETURN f
	END OpenUp;

	PROCEDURE Create* (IN path: ARRAY OF CHAR): File;
	(** Пустой файл на запись (создаётся, старое содержимое стирается); NIL — не вышло. *)
	BEGIN
		RETURN Wrap(Os.hook.FOpen(path, TRUE))
	END Create;

	PROCEDURE ReadAll* (f: File; VAR buf: ARRAY OF BYTE; n: INTEGER): BOOLEAN;
	(** Прочитать ровно n байт подряд в начало buf; FALSE — файл короче. *)
		VAR k: INTEGER;
	BEGIN
		IF n = 0 THEN RETURN TRUE END;
		ASSERT(n <= LEN(buf), 20);
		k := Os.hook.FReadAt(f.fd, f.pos, S.ADR(buf[0]), n);
		IF k # n THEN RETURN FALSE END;
		INC(f.pos, n);
		RETURN TRUE
	END ReadAll;

	PROCEDURE Read* (f: File; VAR buf: ARRAY OF BYTE; max: INTEGER): INTEGER;
	(** Прочитать до max байт (меньше — конец файла). *)
		VAR k: INTEGER;
	BEGIN
		IF max <= 0 THEN RETURN 0 END;
		ASSERT(max <= LEN(buf), 20);
		k := Os.hook.FReadAt(f.fd, f.pos, S.ADR(buf[0]), max);
		IF k > 0 THEN INC(f.pos, k) ELSE k := 0 END;
		RETURN k
	END Read;

	PROCEDURE WriteAll* (f: File; IN buf: ARRAY OF BYTE; n: INTEGER): BOOLEAN;
	(** Записать n байт подряд из начала buf. *)
	BEGIN
		IF n = 0 THEN RETURN TRUE END;
		ASSERT(n <= LEN(buf), 20);
		IF ~Os.hook.FWriteAt(f.fd, f.pos, S.ADR(buf[0]), n) THEN RETURN FALSE END;
		INC(f.pos, n);
		RETURN TRUE
	END WriteAll;

	PROCEDURE Close* (f: File);
	BEGIN
		IF f # NIL THEN Os.hook.FClose(f.fd); f.fd := -1 END
	END Close;

END ObxFile.
