MODULE CryptoFileSync;
(**
	Сброс файла на диск по месту (Files.Locator) и имени для хранилищ состояния (CryptoSigState.FileStore, ADR см. docs/adr/README.md, п.57 очереди).

	Модуль Files платформы BlackBox описывает файл без дескриптора ОС и без «сбросить на диск», а Os с FSync есть только
	у ядра active; CryptoSigState собирается и на std. Поэтому сброс — отдельный фасад по месту и имени файла (полный путь делегат берёт у Locator платформы: LinFiles, WinFiles): делегат
	(CryptoFileSync__Lin: open, fdatasync, close и fsync каталога; CryptoFileSync__Win: CreateFileW, FlushFileBuffers,
	CloseHandle) подгружает тело модуля по Dialog.platform и ставит вызовом Set (приём CryptoOsRandom). Без делегата
	(платформа не известна) hook = NIL: сброса нет, вызывающий решает сам. Без выделений в куче.
*)

	IMPORT Kernel, Dialog, Files;

	TYPE
		Hook* = POINTER TO ABSTRACT RECORD END;

	VAR
		hook-: Hook;

	PROCEDURE (h: Hook) File* (loc: Files.Locator; IN name: Files.Name): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — данные файла name в каталоге loc на диске; FALSE — файл не открыт или сброс отказал. *)

	PROCEDURE (h: Hook) Dir* (loc: Files.Locator), NEW, ABSTRACT;
	(** Сбросить записи каталога loc (после переименования); на Windows ничего: каталог не открывается как файл. *)

	PROCEDURE Set* (h: Hook);
	BEGIN
		hook := h
	END Set;

	PROCEDURE File* (loc: Files.Locator; IN name: Files.Name): BOOLEAN;
	BEGIN
		RETURN (hook # NIL) & (loc # NIL) & hook.File(loc, name)
	END File;

	PROCEDURE Dir* (loc: Files.Locator);
	BEGIN
		IF (hook # NIL) & (loc # NIL) THEN hook.Dir(loc) END
	END Dir;

BEGIN
	IF Dialog.platform = Dialog.windows THEN
		Kernel.LoadMod("CryptoFileSync__Win")
	ELSIF Dialog.platform = Dialog.linux THEN
		Kernel.LoadMod("CryptoFileSync__Lin")
	END
END CryptoFileSync.
