MODULE WebOs;
(** Платформа под Web (ADR 0085, «Web на Windows»): время, TCP_NODELAY и синхронный доступ к файлам для WebStatic.
	Фасад без платформенного кода: делегат (WebOs__Lin, WebOs__Win) подгружается телом модуля по Dialog.platform и
	ставит себя вызовом Set — тот же приём, что у ActorVOs и CommTCP. Пути — UTF-8, разделитель «/». *)

	IMPORT S := SYSTEM, Kernel, Dialog;

	CONST
		kindNone* = 0; kindFile* = 1; kindDir* = 2;

	TYPE
		Hook* = POINTER TO ABSTRACT RECORD END;

	VAR
		hook-: Hook;

	PROCEDURE (h: Hook) Time* (): LONGINT, NEW, ABSTRACT;
	(** Пост: настенные часы, секунды от 1.1.1970 UTC. *)

	PROCEDURE (h: Hook) NoDelay* (fd: INTEGER), NEW, ABSTRACT;
	(** Включить TCP_NODELAY на сокете fd; ошибка игнорируется. *)

	PROCEDURE (h: Hook) Stat* (IN path: ARRAY OF SHORTCHAR; OUT kind: INTEGER; OUT size, mtime: LONGINT), NEW, ABSTRACT;
	(** kind — kindNone (нет или не прочесть), kindFile, kindDir; size — байты, mtime — секунды от 1.1.1970 UTC. *)

	PROCEDURE (h: Hook) Open* (IN path: ARRAY OF SHORTCHAR): INTEGER, NEW, ABSTRACT;
	(** Файл на чтение. Пост: дескриптор >= 0; -1 — не открылся. *)

	PROCEDURE (h: Hook) Seek* (fd: INTEGER; pos: LONGINT): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) Read* (fd: INTEGER; a: S.ADDRESS; max: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Пост: прочитано байт; 0 — конец или ошибка. *)

	PROCEDURE (h: Hook) Close* (fd: INTEGER), NEW, ABSTRACT;

	PROCEDURE (h: Hook) MakeDir* (IN path: ARRAY OF SHORTCHAR), NEW, ABSTRACT;
	(** Каталог; уже есть или не вышло — без последствий (для тестов и подготовки корня файлов). *)

	PROCEDURE (h: Hook) Create* (IN path: ARRAY OF SHORTCHAR): INTEGER, NEW, ABSTRACT;
	(** Файл на запись, пустой. Пост: дескриптор >= 0; -1 — не вышло. Закрывается Close. *)

	PROCEDURE (h: Hook) Write* (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Пост: записано байт; меньше n — ошибка. *)

	PROCEDURE Set* (h: Hook);
	BEGIN
		hook := h
	END Set;

	PROCEDURE Time* (): LONGINT;
	BEGIN
		RETURN hook.Time()
	END Time;

	PROCEDURE NoDelay* (fd: INTEGER);
	BEGIN
		hook.NoDelay(fd)
	END NoDelay;

	PROCEDURE Stat* (IN path: ARRAY OF SHORTCHAR; OUT kind: INTEGER; OUT size, mtime: LONGINT);
	BEGIN
		hook.Stat(path, kind, size, mtime)
	END Stat;

	PROCEDURE Open* (IN path: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN hook.Open(path)
	END Open;

	PROCEDURE Seek* (fd: INTEGER; pos: LONGINT): BOOLEAN;
	BEGIN
		RETURN hook.Seek(fd, pos)
	END Seek;

	PROCEDURE Read* (fd: INTEGER; a: S.ADDRESS; max: INTEGER): INTEGER;
	BEGIN
		RETURN hook.Read(fd, a, max)
	END Read;

	PROCEDURE Close* (fd: INTEGER);
	BEGIN
		hook.Close(fd)
	END Close;

	PROCEDURE MakeDir* (IN path: ARRAY OF SHORTCHAR);
	BEGIN
		hook.MakeDir(path)
	END MakeDir;

	PROCEDURE Create* (IN path: ARRAY OF SHORTCHAR): INTEGER;
	BEGIN
		RETURN hook.Create(path)
	END Create;

	PROCEDURE Write* (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER;
	BEGIN
		RETURN hook.Write(fd, a, n)
	END Write;

BEGIN
	IF Dialog.platform = Dialog.windows THEN
		Kernel.LoadMod("WebOs__Win")
	ELSIF Dialog.platform = Dialog.linux THEN
		Kernel.LoadMod("WebOs__Lin")
	END
END WebOs.
