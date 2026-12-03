MODULE KvLin;
(** Файл базы Kv: KvStore.Store поверх файлов ActorVOs (Linux и Windows, ADR 0085).

	Файл открывается прямо через ОС (ActorVOs: open/pread-запись/fsync на Linux, CreateFileW/FlushFileBuffers на
	Windows), мимо модуля Files: Files.File не отдаёт дескриптор, а File.Flush только передаёт буферы ядру ОС и не
	ждёт носителя. Sync ждёт носителя: после него записанные страницы переживают выключение питания.
	Имя модуля историческое (первым был Linux).

	Вызовы синхронные и блокируют всю систему задач на время ввода-вывода:
	внутри них нет точек переключения. *)

	IMPORT SYSTEM, Os := ActorVOs, KvPages, KvStore;

	CONST
		size = KvPages.size;

	TYPE
		Store = POINTER TO RECORD (KvStore.Store)
			fd: INTEGER;	(* -1 — закрыт *)
			n: INTEGER	(* страниц в файле *)
		END;

	PROCEDURE (s: Store) Read* (id: INTEGER; VAR buf: ARRAY OF BYTE; beg: INTEGER; OUT res: INTEGER);
	BEGIN
		ASSERT(s.fd >= 0, 20); ASSERT(id >= 0, 21); ASSERT(LEN(buf) >= beg + size, 22);
		res := KvStore.ioError;
		IF (id < s.n) & (Os.hook.FReadAt(s.fd, LONG(id) * size, SYSTEM.ADR(buf[beg]), size) = size) THEN res := KvStore.ok END
	END Read;

	PROCEDURE (s: Store) Write* (id: INTEGER; IN buf: ARRAY OF BYTE; beg: INTEGER; OUT res: INTEGER);
	BEGIN
		ASSERT(s.fd >= 0, 20); ASSERT(id >= 0, 21); ASSERT(LEN(buf) >= beg + size, 22);
		res := KvStore.ioError;
		IF Os.hook.FWriteAt(s.fd, LONG(id) * size, SYSTEM.ADR(buf[beg]), size) THEN
			res := KvStore.ok;
			IF id >= s.n THEN s.n := id + 1 END
		END
	END Write;

	PROCEDURE (s: Store) Sync* (OUT res: INTEGER);
	BEGIN
		ASSERT(s.fd >= 0, 20);
		IF Os.hook.FSync(s.fd) THEN res := KvStore.ok ELSE res := KvStore.ioError END
	END Sync;

	PROCEDURE (s: Store) Pages* (): INTEGER;
	BEGIN
		RETURN s.n
	END Pages;

	PROCEDURE (s: Store) Close*;
	BEGIN
		IF s.fd >= 0 THEN Os.hook.FClose(s.fd); s.fd := -1 END
	END Close;

	PROCEDURE (s: Store) FINALIZE-;
	BEGIN
		s.Close
	END FINALIZE;

	PROCEDURE Open* (IN path: ARRAY OF CHAR; OUT st: KvStore.Store; OUT res: INTEGER);
	(** Открыть или создать файл path (на Linux права 0600).
		Пост: res = KvStore.ok — st открыт; иначе st = NIL, res = ioError. *)
		VAR s: Store; len: LONGINT;
	BEGIN
		st := NIL; res := KvStore.ioError;
		NEW(s);
		s.fd := Os.hook.FOpen(path, FALSE);
		IF s.fd >= 0 THEN
			len := Os.hook.FLength(s.fd);
			IF len >= 0 THEN
				s.n := SHORT(len DIV size); st := s; res := KvStore.ok
			ELSE s.Close
			END
		END
	END Open;

	PROCEDURE Delete* (IN path: ARRAY OF CHAR);
	(** Удалить файл path; отсутствие файла не ошибка. *)
	BEGIN
		Os.hook.FRemove(path)
	END Delete;

END KvLin.
