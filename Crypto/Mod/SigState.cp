MODULE CryptoSigState;
(**
	Состояние ключа подписи с состоянием (LMS/HSS, XMSS/XMSS^MT): хранилище счётчика листьев и его запечатывание.

	Подпись с состоянием опасна одним: повторным использованием одноразового ключа. Поэтому счётчик листьев
	сохраняется в хранилище ДО выдачи подписи, а потерянное или испорченное состояние означает отказ подписывать,
	а не подпись с нуля. Хранилище — `Store`: `Load` читает запечатанный блоб, `Save` записывает его целиком.
	Запечатывание — `Seal`/`Open`: к телу состояния добавляется вид ключа и SHA-256 от всего блоба; `Open`
	возвращает длину тела или -1, если блоб обрезан, испорчен или от другого вида ключа.

	Тело состояния — счётчики и метка ключа; что именно в нём, решают `CryptoLMS` и `CryptoXMSS`.
	`MemStore` держит блоб в памяти процесса: для испытаний и для подписей, которые не переживают процесс.
	`FileStore` пишет файл через временное имя и переименование: оборванная запись не видна под основным именем.
	Перед переименованием временный файл сбрасывается на диск (`CryptoFileSync`: Linux — fdatasync, Windows —
	FlushFileBuffers), после — запись каталога (Linux — fsync каталога, Windows — FlushFileBuffers каталога с
	FILE_FLAG_BACKUP_SEMANTICS): после сбоя питания под основным именем
	новый счётчик. Сброс не удался — `Save` отказывает, подписи нет. `sync := FALSE` выключает сброс (испытания,
	замеры); платформа без делегата (`CryptoFileSync.hook = NIL`) пишет без сброса, как раньше. `syncs` — число
	сброшенных файлов, `dirSyncs` — каталогов; отказ сброса каталога — `Save` FALSE, причина ОС в `dirErr`. Состояние по-прежнему читается при каждом `Sign`, а не один раз при создании подписывающего. *)

	IMPORT Files, Hashes := CryptoHashes, SHA256 := CryptoSHA256, CryptoFileSync;

	CONST
		MaxBlob* = 160;
		KindLms* = 1; KindXmss* = 2;
		Ok* = 0; Absent* = 1; Failed* = 2;
		Head = 8; Tail = 32;
		M0 = 66; M1 = 66; M2 = 83; M3 = 84;	(* "BBST" *)

		(** порчи — только для тестов *)
		mutNoSync* = 0;	(** FileStore.Save не сбрасывает файл на диск *)
		mutNoDirSync* = 1;	(** FileStore.Save не сбрасывает каталог после переименования *)

	TYPE
		Store* = POINTER TO ABSTRACT RECORD END;
		MemStore* = POINTER TO RECORD (Store)
			blob: ARRAY MaxBlob OF SHORTCHAR;
			len: INTEGER;
			failSave, failLoad: BOOLEAN;
			saves, loads: INTEGER
		END;
		FileStore* = POINTER TO RECORD (Store)
			loc: Files.Locator;
			name: Files.Name
		END;

	VAR
		sync*: BOOLEAN;	(** FileStore.Save сбрасывает файл на диск; по умолчанию TRUE *)
		syncs-: INTEGER;	(** сброшено файлов (FileStore.Save) *)
		dirSyncs-: INTEGER;	(** сброшено каталогов (FileStore.Save, после переименования) *)
		dirErr-: INTEGER;	(** причина последнего отказа сброса каталога (errno / GetLastError); 0 — не было *)
		mutations*: SET;

	PROCEDURE (s: Store) Load* (VAR blob: ARRAY OF SHORTCHAR; VAR len: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Ok — блоб прочитан; Absent — состояния ещё нет; Failed — состояние не прочитать. *)

	PROCEDURE (s: Store) Save* (IN blob: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** TRUE — блоб записан целиком. *)

	PROCEDURE Put32 (VAR b: ARRAY OF SHORTCHAR; ofs, v: INTEGER);
	BEGIN
		b[ofs] := SHORT(CHR(ASH(v, -24) MOD 256)); b[ofs + 1] := SHORT(CHR(ASH(v, -16) MOD 256));
		b[ofs + 2] := SHORT(CHR(ASH(v, -8) MOD 256)); b[ofs + 3] := SHORT(CHR(v MOD 256))
	END Put32;

	PROCEDURE Get32 (IN b: ARRAY OF SHORTCHAR; ofs: INTEGER): INTEGER;
	BEGIN
		RETURN ((ORD(b[ofs]) * 256 + ORD(b[ofs + 1])) * 256 + ORD(b[ofs + 2])) * 256 + ORD(b[ofs + 3])
	END Get32;

	PROCEDURE Seal* (kind: INTEGER; IN body: ARRAY OF SHORTCHAR; blen: INTEGER; VAR blob: ARRAY OF SHORTCHAR;
			VAR len: INTEGER): BOOLEAN;
		(* блоб = "BBST" || вид (4) || тело || SHA-256 от всего предыдущего *)
		VAR h: Hashes.Hash; i: INTEGER;
	BEGIN
		len := 0;
		IF (blen < 0) OR (LEN(body) < blen) OR (LEN(blob) < Head + blen + Tail) THEN RETURN FALSE END;
		blob[0] := SHORT(CHR(M0)); blob[1] := SHORT(CHR(M1)); blob[2] := SHORT(CHR(M2)); blob[3] := SHORT(CHR(M3));
		Put32(blob, 4, kind);
		FOR i := 0 TO blen - 1 DO blob[Head + i] := body[i] END;
		h := SHA256.NewHash();
		h.Initialize; h.Update(blob, 0, Head + blen); h.GetHash(blob, Head + blen);
		len := Head + blen + Tail;
		RETURN TRUE
	END Seal;

	PROCEDURE Open* (kind: INTEGER; IN blob: ARRAY OF SHORTCHAR; len: INTEGER; VAR body: ARRAY OF SHORTCHAR): INTEGER;
		(* длина тела или -1: блоб не от этого вида, обрезан, испорчен или не помещается в body *)
		VAR h: Hashes.Hash; sum: ARRAY 32 OF SHORTCHAR; blen, i: INTEGER;
	BEGIN
		IF (len < Head + Tail) OR (len > MaxBlob) OR (LEN(blob) < len) OR (LEN(body) < len - Head - Tail) THEN RETURN -1 END;
		IF (ORD(blob[0]) # M0) OR (ORD(blob[1]) # M1) OR (ORD(blob[2]) # M2) OR (ORD(blob[3]) # M3) THEN RETURN -1 END;
		IF Get32(blob, 4) # kind THEN RETURN -1 END;
		blen := len - Head - Tail;
		h := SHA256.NewHash();
		h.Initialize; h.Update(blob, 0, Head + blen); h.GetHash(sum, 0);
		FOR i := 0 TO 31 DO
			IF sum[i] # blob[Head + blen + i] THEN RETURN -1 END
		END;
		FOR i := 0 TO blen - 1 DO body[i] := blob[Head + i] END;
		RETURN blen
	END Open;

	PROCEDURE (s: MemStore) Load* (VAR blob: ARRAY OF SHORTCHAR; VAR len: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		INC(s.loads);
		IF s.failLoad THEN RETURN Failed END;
		IF s.len = 0 THEN RETURN Absent END;
		IF LEN(blob) < s.len THEN RETURN Failed END;
		FOR i := 0 TO s.len - 1 DO blob[i] := s.blob[i] END;
		len := s.len;
		RETURN Ok
	END Load;

	PROCEDURE (s: MemStore) Save* (IN blob: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF s.failSave OR (len < 0) OR (len > MaxBlob) OR (LEN(blob) < len) THEN RETURN FALSE END;
		FOR i := 0 TO len - 1 DO s.blob[i] := blob[i] END;
		s.len := len;
		INC(s.saves);
		RETURN TRUE
	END Save;

	PROCEDURE (s: MemStore) SetFail* (save, load: BOOLEAN), NEW;
	(** Для испытаний: отказ записи или чтения состояния. *)
	BEGIN s.failSave := save; s.failLoad := load END SetFail;

	PROCEDURE (s: MemStore) Saves* (): INTEGER, NEW;
	BEGIN RETURN s.saves END Saves;

	PROCEDURE NewMemStore* (): MemStore;
		VAR s: MemStore;
	BEGIN
		NEW(s); s.len := 0;
		RETURN s
	END NewMemStore;

	PROCEDURE TempName (IN name: Files.Name; OUT tmp: Files.Name);
		VAR i: INTEGER;
	BEGIN
		tmp := ""; i := 0;
		WHILE (i < 31) & (name[i] # 0X) DO tmp[i] := name[i]; INC(i) END;
		tmp[i] := 0X;	(* без него за именем — мусор стека: имя длиннее предела, ENAMETOOLONG *)
		tmp := tmp + "~t"
	END TempName;

	PROCEDURE (s: FileStore) Load* (VAR blob: ARRAY OF SHORTCHAR; VAR len: INTEGER): INTEGER;
		VAR f: Files.File; r: Files.Reader; n, i: INTEGER; bytes: ARRAY MaxBlob OF BYTE;
	BEGIN
		len := 0;
		f := Files.dir.Old(s.loc, s.name, Files.shared);
		IF f = NIL THEN RETURN Absent END;
		n := f.Length();
		IF (n < Head + Tail) OR (n > MaxBlob) OR (LEN(blob) < n) THEN f.Close; RETURN Failed END;
		r := f.NewReader(NIL); r.SetPos(0); r.ReadBytes(bytes, 0, n);
		IF r.Pos() # n THEN f.Close; RETURN Failed END;
		f.Close;
		FOR i := 0 TO n - 1 DO blob[i] := SHORT(CHR(bytes[i])) END;
		len := n;
		RETURN Ok
	END Load;

	PROCEDURE (s: FileStore) Save* (IN blob: ARRAY OF SHORTCHAR; len: INTEGER): BOOLEAN;
		VAR f: Files.File; w: Files.Writer; tmp: Files.Name; res, i, err: INTEGER; bytes: ARRAY MaxBlob OF BYTE; doSync: BOOLEAN;
	BEGIN
		IF (len < 0) OR (len > MaxBlob) OR (LEN(blob) < len) THEN RETURN FALSE END;
		FOR i := 0 TO len - 1 DO bytes[i] := SHORT(ORD(blob[i])) END;
		TempName(s.name, tmp);
		Files.dir.Delete(s.loc, tmp);
		f := Files.dir.New(s.loc, Files.dontAsk);
		IF f = NIL THEN RETURN FALSE END;
		w := f.NewWriter(NIL); w.WriteBytes(bytes, 0, len);
		f.Register(tmp, "", Files.dontAsk, res);
		IF res # 0 THEN RETURN FALSE END;
		f.Close;
		doSync := sync & (CryptoFileSync.hook # NIL);
		IF doSync & ~(mutNoSync IN mutations) THEN
			IF ~CryptoFileSync.File(s.loc, tmp) THEN Files.dir.Delete(s.loc, tmp); RETURN FALSE END;
			INC(syncs)
		END;
		Files.dir.Rename(s.loc, tmp, s.name, Files.dontAsk);
		IF s.loc.res # 0 THEN Files.dir.Delete(s.loc, tmp); RETURN FALSE END;
		IF doSync & ~(mutNoDirSync IN mutations) THEN
			(* имя уже переименовано, но запись каталога не стойкая: счётчик листьев не считается сохранённым *)
			IF ~CryptoFileSync.Dir(s.loc, err) THEN dirErr := err; RETURN FALSE END;
			INC(dirSyncs)
		END;
		RETURN TRUE
	END Save;

	PROCEDURE NewFileStore* (IN path: ARRAY OF CHAR; IN name: Files.Name): FileStore;
		(* path — каталог, name — имя файла состояния; каталог должен существовать *)
		VAR s: FileStore;
	BEGIN
		NEW(s); s.loc := Files.dir.This(path); s.name := name;
		RETURN s
	END NewFileStore;

BEGIN
	sync := TRUE

END CryptoSigState.
