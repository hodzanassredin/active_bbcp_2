MODULE Crypto_devFileSync;
(** Сброс на диск для хранилища состояния (CryptoFileSync, CryptoSigState.FileStore; ADR 0102, 0211, 0213):
	Save сбрасывает временный файл и каталог (счётчики syncs и dirSyncs), sync := FALSE — без сброса, сброс
	несуществующего файла или каталога — отказ с причиной ОС. Не зависит от платформы: на Linux fdatasync/fsync,
	на Windows FlushFileBuffers (каталог — FILE_FLAG_BACKUP_SEMANTICS). Отдельно от Crypto_devLMS, чтобы гонять
	под wine без долгих подписей LMS. *)

	IMPORT SigState := CryptoSigState, FileSync := CryptoFileSync, Files, UnitAssert, UnitRunner;

	PROCEDURE TestSaveSyncs*;
		VAR path: ARRAY 256 OF CHAR; fs: SigState.FileStore; blob: ARRAY 64 OF SHORTCHAR; n0, d0, i: INTEGER;
			loc: Files.Locator; name, tmp: Files.Name;
	BEGIN
		UnitRunner.TempDir(path); loc := Files.dir.This(path);
		name := "fsync-state.bin"; tmp := "fsync-state.bin~t";
		UnitAssert.True(FileSync.hook # NIL, "делегат сброса на этой платформе есть");
		FOR i := 0 TO 47 DO blob[i] := SHORT(CHR(i)) END;
		fs := SigState.NewFileStore(path, name);
		n0 := SigState.syncs; d0 := SigState.dirSyncs;
		UnitAssert.True(fs.Save(blob, 48), "состояние записано");
		UnitAssert.EqualInt(n0 + 1, SigState.syncs, "файл сброшен один раз");
		UnitAssert.EqualInt(d0 + 1, SigState.dirSyncs, "каталог сброшен один раз");
		UnitAssert.True(fs.Save(blob, 48), "вторая запись");
		UnitAssert.EqualInt(d0 + 2, SigState.dirSyncs, "второй сброс каталога");
		SigState.sync := FALSE;
		UnitAssert.True(fs.Save(blob, 48), "запись без сброса");
		SigState.sync := TRUE;
		UnitAssert.EqualInt(n0 + 2, SigState.syncs, "sync = FALSE не сбрасывает файл");
		UnitAssert.EqualInt(d0 + 2, SigState.dirSyncs, "sync = FALSE не сбрасывает каталог");
		UnitAssert.True(FileSync.File(loc, name), "сброс существующего файла");
		UnitAssert.True(~FileSync.File(loc, "no-such-file.bin"), "сброс несуществующего файла — отказ");
		Files.dir.Delete(loc, name); Files.dir.Delete(loc, tmp)
	END TestSaveSyncs;

	PROCEDURE TestDirSync*;
		VAR path: ARRAY 256 OF CHAR; loc: Files.Locator; err: INTEGER; fs: SigState.FileStore; blob: ARRAY 8 OF SHORTCHAR;
	BEGIN
		UnitRunner.TempDir(path); loc := Files.dir.This(path);
		(* каталог Files создаёт лениво, при первой регистрации файла *)
		SigState.sync := FALSE; fs := SigState.NewFileStore(path, "fsync-dir.bin");
		UnitAssert.True(fs.Save(blob, 8), "каталог создан записью"); SigState.sync := TRUE;
		err := 12345;
		UnitAssert.True(FileSync.Dir(loc, err), "сброс существующего каталога");
		UnitAssert.EqualInt(0, err, "без причины отказа");
		loc := loc.This("no-such-dir");
		UnitAssert.True(~FileSync.Dir(loc, err), "сброс несуществующего каталога — отказ");
		UnitAssert.True(err # 0, "отказ с причиной ОС");
		Files.dir.Delete(Files.dir.This(path), "fsync-dir.bin")
	END TestDirSync;

END Crypto_devFileSync.
