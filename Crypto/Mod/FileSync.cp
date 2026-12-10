MODULE CryptoFileSync;
(**
	Сброс файла на диск по месту (Files.Locator) и имени для хранилищ состояния (CryptoSigState.FileStore, ADR см. docs/adr/README.md, п.57 очереди).

	Модуль Files платформы BlackBox описывает файл без дескриптора ОС и без «сбросить на диск», а Os с FSync есть только
	у ядра active; CryptoSigState собирается и на std. Поэтому сброс — отдельный фасад по месту и имени файла (полный путь делегат берёт у Locator платформы: LinFiles, WinFiles): делегат
	(CryptoFileSync__Lin: open, fdatasync, close и fsync каталога; CryptoFileSync__Win: CreateFileW, FlushFileBuffers,
	CloseHandle, каталог — с FILE_FLAG_BACKUP_SEMANTICS) подгружает тело модуля по Dialog.platform и ставит вызовом Set (приём CryptoOsRandom). Без делегата
	(платформа не известна) hook = NIL: сброса нет, вызывающий решает сам. Без выделений в куче.
*)

	IMPORT Kernel, Dialog, Files;

	TYPE
		Hook* = POINTER TO ABSTRACT RECORD END;

	VAR
		hook-: Hook;

	PROCEDURE (h: Hook) File* (loc: Files.Locator; IN name: Files.Name): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — данные файла name в каталоге loc на диске; FALSE — файл не открыт или сброс отказал. *)

	PROCEDURE (h: Hook) Dir* (loc: Files.Locator; OUT err: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Сбросить записи каталога loc (после переименования). Пост: TRUE — сброшено; FALSE — err: причина ОС (errno на
		Linux, GetLastError на Windows; -1 — путь не построен). *)

	PROCEDURE Set* (h: Hook);
	BEGIN
		hook := h
	END Set;

	PROCEDURE File* (loc: Files.Locator; IN name: Files.Name): BOOLEAN;
	BEGIN
		RETURN (hook # NIL) & (loc # NIL) & hook.File(loc, name)
	END File;

	PROCEDURE Dir* (loc: Files.Locator; OUT err: INTEGER): BOOLEAN;
	BEGIN
		err := -1;
		RETURN (hook # NIL) & (loc # NIL) & hook.Dir(loc, err)
	END Dir;

BEGIN
	IF Dialog.platform = Dialog.windows THEN
		Kernel.LoadMod("CryptoFileSync__Win")
	ELSIF Dialog.platform = Dialog.linux THEN
		Kernel.LoadMod("CryptoFileSync__Lin")
	END
END CryptoFileSync.
