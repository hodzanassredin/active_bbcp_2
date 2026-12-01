MODULE ActorVJournal;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Хранилища и журналы для виртуальных акторов ActorVGrain
	(docs/vactors-plan.md, шаг 4; ADR 0048).

	FileStore — хранилище снимков в одном файле «только дозапись»: запись —
	заголовок 24 байта (магия, номер вида, длина или -1 — удаление, сумма,
	ключ) и байты до кратного 8. Указатель «(вид, ключ) -> место в файле»
	— таблица вне кучи; открытие читает файл и строит её. Переписанная и
	удалённая запись остаётся в файле (garbage) до Compact: живые записи
	переписываются в новый файл, fsync, rename поверх старого. Sync — fsync.
	Недописанный хвост (сумма не сошлась, запись обрезана) при открытии
	отбрасывается переписью файла.

	FileLog — журнал пачек в одном файле: первая запись — основание
	(номер последней срезанной записи), за ней записи пачек с номерами
	основание + 1, +2, … Append — заголовок, байты, fdatasync: запись
	стойкая, когда Append вернул TRUE. Trim переписывает файл с новым
	основанием и записями после него (fsync, rename, fsync каталога).
	Открытие проверяет суммы и непрерывность номеров; хвост после первой
	плохой записи отбрасывается переписью файла.

	JournalLog — журнал пачек поверх ActorJournal.Journal: один поток,
	пачка — событие. Так пачки пишутся в ActorFileJournal, ActorKvJournal
	(фиксация с Sync) и RaftJournal.Client (запись после фиксации
	большинством; Append с ожиданием — только из задачи). Trim — снимок
	потока с пустыми байтами: Read начинает после его номера.

	Ввод-вывод — прямо через libc (open, lseek64, read, write, fsync):
	вызовы синхронные, на время записи останавливают все задачи.
	Только Linux. *)

	IMPORT S := SYSTEM, Utf, Libc := LinLibc, ActorJournal, VG := ActorVGrain;

	CONST
		ok* = 0;
		ioError* = 1;	(** файл не открыт или не прочитан *)

		(** порчи — только для тестов *)
		mutNoSum* = 0;	(** открытие не сверяет суммы: испорченный хвост читается *)
		mutKeepDeleted* = 1;	(** открытие не учитывает записи удаления *)
		mutNoTrimBase* = 2;	(** Trim не пишет основание: номера начинаются заново *)

		storeMagic = 56475331H;	(* "VGS1" *)
		logMagic = 56474C31H;	(* "VGL1" *)
		baseMagic = 56474C42H;	(* "VGLB" *)
		head = 24;
		page = 4096;

	TYPE
		FRec = RECORD key, off: LONGINT; kind, len: INTEGER END;
		FE = POINTER [untagged] TO FRec;

		Names = POINTER TO ARRAY OF POINTER TO ARRAY OF CHAR;
		Bytes = POINTER TO ARRAY OF BYTE;

		(* последовательное чтение файла кусками *)
		Scan = RECORD fd: INTEGER; buf: Bytes; beg: LONGINT; n: INTEGER END;

		FileStore* = POINTER TO LIMITED RECORD (VG.Store)
			count-: INTEGER;	(** живых записей *)
			bytes-, garbage-, size-: LONGINT;	(** байт живых; брошенных; длина файла *)
			minGarbage*: LONGINT;	(** Compact убирает от стольких брошенных байт; по умолчанию 16 МБ *)
			fd: INTEGER;
			path: POINTER TO ARRAY OF CHAR;
			tab: S.ADDRESS; cap: INTEGER;
			names: Names; nNames: INTEGER;
			wb: Bytes
		END;

		FileLog* = POINTER TO LIMITED RECORD (VG.Log)
			base-, last-: LONGINT;	(** основание (срезано по него) и последняя запись *)
			size-: LONGINT;	(** длина файла *)
			fd: INTEGER;
			path: POINTER TO ARRAY OF CHAR;
			wb: Bytes
		END;

		JournalLog* = POINTER TO LIMITED RECORD (VG.Log)
			j-: ActorJournal.Journal;
			stream: ActorJournal.Name
		END;

		Sink = POINTER TO RECORD (ActorJournal.Sink) r: VG.LogReader; stop: BOOLEAN END;

	VAR
		mutations*: SET;

	(* --- файлы ------------------------------------------------------------------- *)

	PROCEDURE Utf8 (IN s: ARRAY OF CHAR; OUT u: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR r: INTEGER;
	BEGIN
		Utf.StringToUtf8(s, u, r); RETURN r = 0
	END Utf8;

	PROCEDURE OpenFile (IN path: ARRAY OF CHAR; trunc: BOOLEAN): INTEGER;
		VAR u: ARRAY 1024 OF SHORTCHAR; fl: SET;
	BEGIN
		IF ~Utf8(path, u) THEN RETURN -1 END;
		fl := Libc.O_RDWR + Libc.O_CREAT + Libc.O_CLOEXEC; IF trunc THEN fl := fl + Libc.O_TRUNC END;
		RETURN Libc.open(u, fl, {7, 8})
	END OpenFile;

	PROCEDURE Close (VAR fd: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF fd >= 0 THEN r := Libc.close(fd); fd := -1 END
	END Close;

	PROCEDURE WriteAt (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): BOOLEAN;
		VAR put, w: INTEGER;
	BEGIN
		IF Libc.lseek64(fd, off, Libc.SEEK_SET) # off THEN RETURN FALSE END;
		put := 0; w := 1;
		WHILE (put < n) & (w > 0) DO
			w := S.VAL(INTEGER, Libc.write(fd, a + put, n - put)); IF w > 0 THEN INC(put, w) END
		END;
		RETURN put = n
	END WriteAt;

	PROCEDURE ReadAt (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): INTEGER;
		VAR got, w: INTEGER;
	BEGIN
		IF Libc.lseek64(fd, off, Libc.SEEK_SET) # off THEN RETURN 0 END;
		got := 0; w := 1;
		WHILE (got < n) & (w > 0) DO
			w := S.VAL(INTEGER, Libc.read(fd, a + got, n - got)); IF w > 0 THEN INC(got, w) END
		END;
		RETURN got
	END ReadAt;

	PROCEDURE Length (fd: INTEGER): LONGINT;
	BEGIN
		RETURN Libc.lseek64(fd, 0, Libc.SEEK_END)
	END Length;

	PROCEDURE SyncDir (IN path: ARRAY OF CHAR);
	(* fsync каталога файла path: rename стоек *)
		VAR d: ARRAY 1024 OF CHAR; u: ARRAY 1024 OF SHORTCHAR; i, slash, fd, r: INTEGER;
	BEGIN
		slash := -1; i := 0; WHILE path[i] # 0X DO IF path[i] = "/" THEN slash := i END; d[i] := path[i]; INC(i) END;
		IF slash < 0 THEN d := "." ELSIF slash = 0 THEN d := "/" ELSE d[slash] := 0X END;
		IF Utf8(d, u) THEN
			fd := Libc.open(u, Libc.O_RDONLY + Libc.O_CLOEXEC, {});
			IF fd >= 0 THEN r := Libc.fsync(fd); r := Libc.close(fd) END
		END
	END SyncDir;

	PROCEDURE Rename (IN from, to: ARRAY OF CHAR): BOOLEAN;
		VAR a, b: ARRAY 1024 OF SHORTCHAR;
	BEGIN
		RETURN Utf8(from, a) & Utf8(to, b) & (Libc.rename(a, b) = 0)
	END Rename;

	PROCEDURE Remove* (IN path: ARRAY OF CHAR);
	(** Удалить файл path (хранилища или журнала); нет файла — не ошибка. *)
		VAR u: ARRAY 1024 OF SHORTCHAR; r: INTEGER;
	BEGIN
		IF Utf8(path, u) THEN r := Libc.remove(u) END
	END Remove;

	PROCEDURE Map (bytes: S.ADDRESS): S.ADDRESS;
		VAR a: S.ADDRESS;
	BEGIN
		a := Libc.mmap(0, bytes, Libc.PROT_READ + Libc.PROT_WRITE, Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
		IF a = Libc.MAP_FAILED THEN a := 0 END;
		RETURN a
	END Map;

	PROCEDURE Unmap (a, bytes: S.ADDRESS);
		VAR r: INTEGER;
	BEGIN
		IF a # 0 THEN r := Libc.munmap(a, bytes) END
	END Unmap;

	PROCEDURE Off (i, unit: INTEGER): S.ADDRESS;
	(* i * unit в разрядности адреса: в INTEGER произведение переполняется у
	   таблиц больше 2 ГБ (трап 203 у 67 млн ключей, найден tools/stress-vants.sh) *)
		VAR a: S.ADDRESS;
	BEGIN
		a := i; RETURN a * unit
	END Off;

	PROCEDURE Pages (n, unit: INTEGER): S.ADDRESS;
		VAR b: S.ADDRESS;
	BEGIN
		b := n; b := b * unit;
		RETURN (b + (page - 1)) DIV page * page
	END Pages;

	PROCEDURE Sum (a: S.ADDRESS; n: INTEGER; h: INTEGER): INTEGER;
	(* FNV-1a по словам по 4 байта, хвост — по байтам *)
		VAR w: INTEGER; b: BYTE;
	BEGIN
		WHILE n >= 4 DO S.GET(a, w); h := ORD(BITS(h) / BITS(w)) * 16777619; INC(a, 4); DEC(n, 4) END;
		WHILE n > 0 DO S.GET(a, b); h := ORD(BITS(h) / BITS(b MOD 256)) * 16777619; INC(a); DEC(n) END;
		RETURN h
	END Sum;

	PROCEDURE Grow (VAR b: Bytes; n: INTEGER);
		VAR nb: Bytes;
	BEGIN
		IF LEN(b^) < n THEN NEW(nb, MAX(n, 2 * LEN(b^))); b := nb END
	END Grow;

	PROCEDURE Pad (n: INTEGER): INTEGER;
	BEGIN
		RETURN (n + 7) DIV 8 * 8
	END Pad;

	(* сканер: байты [pos, pos + n) файла в sc.buf, адрес — результат или 0 *)
	PROCEDURE At (VAR sc: Scan; pos: LONGINT; n: INTEGER): S.ADDRESS;
		VAR nb: Bytes;
	BEGIN
		IF (pos < sc.beg) OR (pos + n > sc.beg + sc.n) THEN
			IF n > LEN(sc.buf^) THEN NEW(nb, Pad(n) + 65536); sc.buf := nb END;
			sc.beg := pos; sc.n := ReadAt(sc.fd, pos, S.ADR(sc.buf[0]), LEN(sc.buf^));
			IF sc.n < n THEN RETURN 0 END
		END;
		RETURN S.ADR(sc.buf[0]) + SHORT(pos - sc.beg)
	END At;

	(* --- FileStore: указатель ------------------------------------------------------- *)

	PROCEDURE Slot (key: LONGINT; kind, cap: INTEGER): INTEGER;
		VAR x: INTEGER;
	BEGIN
		x := SHORT(key MOD 40000000H) + SHORT((key DIV 40000000H) MOD 40000000H) * 31 + kind * 7919;
		x := x * (-1640531535); x := ORD(BITS(x) / BITS(ASH(x, -15)));
		x := x * (-2048144789); x := ORD(BITS(x) / BITS(ASH(x, -13)));
		RETURN x MOD cap
	END Slot;

	PROCEDURE FAt (st: FileStore; p: INTEGER): FE;
	BEGIN
		RETURN S.VAL(FE, st.tab + Off(p, SIZE(FRec)))
	END FAt;

	PROCEDURE Find (st: FileStore; kind: INTEGER; key: LONGINT; OUT p: INTEGER): BOOLEAN;
		VAR e: FE;
	BEGIN
		p := Slot(key, kind, st.cap);
		LOOP
			e := FAt(st, p);
			IF e.kind = 0 THEN RETURN FALSE END;
			IF (e.kind = kind) & (e.key = key) THEN RETURN TRUE END;
			p := (p + 1) MOD st.cap
		END
	END Find;

	PROCEDURE GrowTab (st: FileStore): BOOLEAN;
		VAR old, t: S.ADDRESS; ocap, i, p: INTEGER; e: FE;
	BEGIN
		ocap := st.cap; old := st.tab;
		IF ocap = 0 THEN st.cap := 1024 ELSE st.cap := 2 * ocap END;
		t := Map(Pages(st.cap, SIZE(FRec)));
		IF t = 0 THEN st.cap := ocap; RETURN FALSE END;
		st.tab := t;
		FOR i := 0 TO ocap - 1 DO
			e := S.VAL(FE, old + Off(i, SIZE(FRec)));
			IF e.kind # 0 THEN IF Find(st, e.kind, e.key, p) THEN END; FAt(st, p)^ := e^ END
		END;
		Unmap(old, Pages(ocap, SIZE(FRec)));
		RETURN TRUE
	END GrowTab;

	PROCEDURE Remember (st: FileStore; kind: INTEGER; key, off: LONGINT; len: INTEGER): BOOLEAN;
	(* указатель: (kind, key) -> off, len; len < 0 — удалить *)
		VAR p, j, h, ol: INTEGER; e, f: FE; i: INTEGER;
	BEGIN
		IF (2 * (st.count + 1) > st.cap) & ~GrowTab(st) THEN RETURN FALSE END;
		IF Find(st, kind, key, p) THEN
			(* len — последнее поле записи: параметром или в LONGINT компилятор amd64
			   читает его 8 байтами, у последней записи таблицы — за краем отображения
			   (трап 203, найден tools/stress-vants.sh); поэтому через локальную *)
			e := FAt(st, p); ol := e.len; DEC(st.bytes, ol); INC(st.garbage, head + Pad(ol));
			IF len < 0 THEN	(* удаление сдвигом назад *)
				INC(st.garbage, head); DEC(st.count);
				i := p; j := p;
				LOOP
					j := (j + 1) MOD st.cap; f := FAt(st, j);
					IF f.kind = 0 THEN EXIT END;
					h := Slot(f.key, f.kind, st.cap);
					IF (i <= j) & ((h <= i) OR (h > j)) OR (i > j) & (h <= i) & (h > j) THEN FAt(st, i)^ := f^; i := j END
				END;
				FAt(st, i).kind := 0;
				RETURN TRUE
			END
		ELSIF len < 0 THEN INC(st.garbage, head); RETURN TRUE
		ELSE INC(st.count)
		END;
		e := FAt(st, p); e.kind := kind; e.key := key; e.off := off; e.len := len; INC(st.bytes, len);
		RETURN TRUE
	END Remember;

	PROCEDURE AddName (st: FileStore; IN name: ARRAY OF CHAR);
		VAR nn: Names; i: INTEGER;
	BEGIN
		IF st.nNames = LEN(st.names) THEN
			NEW(nn, 2 * st.nNames); FOR i := 0 TO st.nNames - 1 DO nn[i] := st.names[i] END; st.names := nn
		END;
		NEW(st.names[st.nNames], LEN(name$) + 1); st.names[st.nNames]^ := name$; INC(st.nNames)
	END AddName;

	PROCEDURE Record (st: FileStore; fd: INTEGER; off: LONGINT; kind: INTEGER; key: LONGINT;
		a: S.ADDRESS; len: INTEGER): BOOLEAN;
	(* запись хранилища в fd по смещению off; len < 0 — удаление *)
		VAR n, h, i: INTEGER;
	BEGIN
		n := head + Pad(MAX(len, 0)); Grow(st.wb, n);
		FOR i := 0 TO n - 1 DO st.wb[i] := 0 END;
		S.PUT(S.ADR(st.wb[0]), storeMagic); S.PUT(S.ADR(st.wb[4]), kind); S.PUT(S.ADR(st.wb[8]), len);
		S.PUT(S.ADR(st.wb[16]), key);
		IF len > 0 THEN S.MOVE(a, S.ADR(st.wb[head]), len) END;
		h := Sum(S.ADR(st.wb[16]), n - 16, Sum(S.ADR(st.wb[4]), 8, -2128831035));
		S.PUT(S.ADR(st.wb[12]), h);
		RETURN WriteAt(fd, off, S.ADR(st.wb[0]), n)
	END Record;

	PROCEDURE Append (st: FileStore; kind: INTEGER; key: LONGINT; a: S.ADDRESS; len: INTEGER; OUT off: LONGINT): BOOLEAN;
	BEGIN
		off := st.size;
		IF ~Record(st, st.fd, off, kind, key, a, len) THEN RETURN FALSE END;
		INC(st.size, head + Pad(MAX(len, 0)));
		RETURN TRUE
	END Append;

	PROCEDURE (st: FileStore) TypeNo* (IN name: ARRAY OF CHAR): INTEGER;
		VAR i: INTEGER; off: LONGINT; s: ARRAY 512 OF CHAR;
	BEGIN
		FOR i := 0 TO st.nNames - 1 DO IF st.names[i]^ = name$ THEN RETURN i + 1 END END;
		s := name$;
		IF ~Append(st, 0, st.nNames + 1, S.ADR(s[0]), 2 * LEN(s$), off) THEN RETURN 0 END;
		AddName(st, name);
		RETURN st.nNames
	END TypeNo;

	PROCEDURE (st: FileStore) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR off: LONGINT;
	BEGIN
		ASSERT(kind > 0, 20); ASSERT((len >= 0) & (len <= LEN(b)), 21); ASSERT(st.fd >= 0, 22);
		IF (2 * (st.count + 1) > st.cap) & ~GrowTab(st) THEN RETURN FALSE END;
		IF len > 0 THEN
			IF ~Append(st, kind, key, S.ADR(b[0]), len, off) THEN RETURN FALSE END
		ELSIF ~Append(st, kind, key, 0, 0, off) THEN RETURN FALSE
		END;
		RETURN Remember(st, kind, key, off, len)
	END Put;

	PROCEDURE (st: FileStore) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
		VAR p, n: INTEGER; e: FE; off: LONGINT;
	BEGIN
		len := 0;
		IF (st.cap = 0) OR ~Find(st, kind, key, p) THEN RETURN FALSE END;
		e := FAt(st, p); len := e.len; off := e.off;
		n := MIN(len, LEN(b));
		IF (n > 0) & (ReadAt(st.fd, off + head, S.ADR(b[0]), n) # n) THEN len := 0; RETURN FALSE END;
		RETURN TRUE
	END Get;

	PROCEDURE (st: FileStore) Delete* (kind: INTEGER; key: LONGINT);
		VAR off: LONGINT; p: INTEGER;
	BEGIN
		IF (st.cap = 0) OR ~Find(st, kind, key, p) THEN RETURN END;
		IF Append(st, kind, key, 0, -1, off) & Remember(st, kind, key, off, -1) THEN END
	END Delete;

	PROCEDURE (st: FileStore) Next* (kind: INTEGER; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(** Обход ключей вида kind по указателю в памяти (без чтения файла).
		Запись, добавленная или удалённая во время обхода, может сдвинуть
		указатель: ключи сначала собирают, потом меняют. *)
		VAR e: FE; ek: INTEGER;
	BEGIN
		key := 0;
		WHILE pos < st.cap DO
			e := FAt(st, pos); ek := e.kind; INC(pos);
			IF ek = kind THEN key := e.key; RETURN TRUE END
		END;
		RETURN FALSE
	END Next;

	PROCEDURE (st: FileStore) Sync* (): BOOLEAN;
	BEGIN
		RETURN (st.fd >= 0) & (Libc.fsync(st.fd) = 0)
	END Sync;

	PROCEDURE Load (st: FileStore): BOOLEAN;
	(* Пост: указатель и словарь построены по целым записям; TRUE — файл цел
	   до конца (иначе хвост с первой плохой записи отброшен из указателя). *)
		VAR sc: Scan; pos, flen, key: LONGINT; a: S.ADDRESS; magic, kind, len, h, n, i: INTEGER;
			name: ARRAY 512 OF CHAR; c: CHAR;
	BEGIN
		flen := Length(st.fd); IF flen < 0 THEN RETURN FALSE END;
		sc.fd := st.fd; NEW(sc.buf, 1000000H); sc.beg := 0; sc.n := 0;
		pos := 0;
		LOOP
			IF pos + head > flen THEN EXIT END;
			a := At(sc, pos, head); IF a = 0 THEN EXIT END;
			S.GET(a, magic); S.GET(a + 4, kind); S.GET(a + 8, len); S.GET(a + 12, h); S.GET(a + 16, key);
			IF (magic # storeMagic) OR (kind < 0) OR (len < -1) THEN EXIT END;
			n := head + Pad(MAX(len, 0));
			IF pos + n > flen THEN EXIT END;
			a := At(sc, pos, n); IF a = 0 THEN EXIT END;
			IF (Sum(a + 16, n - 16, Sum(a + 4, 8, -2128831035)) # h) & ~(mutNoSum IN mutations) THEN EXIT END;
			IF kind = 0 THEN
				IF (key # st.nNames + 1) OR (len < 0) THEN EXIT END;
				i := 0; WHILE (i < len DIV 2) & (i < LEN(name) - 1) DO S.GET(a + head + 2 * i, c); name[i] := c; INC(i) END;
				name[i] := 0X; AddName(st, name)
			ELSIF (len >= 0) OR ~(mutKeepDeleted IN mutations) THEN
				IF ~Remember(st, kind, key, pos, len) THEN RETURN FALSE END
			END;
			INC(pos, n)
		END;
		st.size := pos;
		RETURN pos = flen
	END Load;

	PROCEDURE (st: FileStore) Compact* (): BOOLEAN;
	(** Перепись живых записей в новый файл (путь + ".new"), fsync, rename
		поверх старого, если брошенных байт не меньше minGarbage и не меньше
		живых (иначе ничего). Пост: FALSE — ошибка ввода-вывода, прежний файл цел. *)
		VAR tmp: POINTER TO ARRAY OF CHAR; fd, p, i, el, ek: INTEGER; e: FE; offs: S.ADDRESS; off, x: LONGINT;
			s: ARRAY 512 OF CHAR; data: Bytes; okc: BOOLEAN;
	BEGIN
		ASSERT(st.fd >= 0, 20);
		IF (st.garbage < st.minGarbage) OR (st.garbage < st.bytes) THEN RETURN TRUE END;	(* убирать рано *)
		NEW(tmp, LEN(st.path$) + 5); tmp^ := st.path$ + ".new";
		fd := OpenFile(tmp, TRUE); IF fd < 0 THEN RETURN FALSE END;
		offs := Map(Pages(MAX(st.cap, 1), 8)); IF offs = 0 THEN Close(fd); RETURN FALSE END;
		off := 0; okc := TRUE; NEW(data, 4096);
		FOR i := 0 TO st.nNames - 1 DO
			IF okc THEN
				s := st.names[i]^$;
				okc := Record(st, fd, off, 0, i + 1, S.ADR(s[0]), 2 * LEN(s$)); INC(off, head + Pad(2 * LEN(s$)))
			END
		END;
		p := 0;
		WHILE okc & (p < st.cap) DO
			e := FAt(st, p);
			IF e.kind # 0 THEN
				el := e.len; ek := e.kind; x := e.off;	(* в локальные: см. Remember *)
				Grow(data, MAX(el, 1));
				okc := (el = 0) OR (ReadAt(st.fd, x + head, S.ADR(data[0]), el) = el);
				okc := okc & Record(st, fd, off, ek, e.key, S.ADR(data[0]), el);
				S.PUT(offs + Off(p, 8), off); INC(off, head + Pad(el))
			END;
			INC(p)
		END;
		okc := okc & (Libc.fsync(fd) = 0);
		Close(fd);
		IF okc & Rename(tmp, st.path) THEN
			SyncDir(st.path);
			Close(st.fd); st.fd := OpenFile(st.path, FALSE);
			FOR p := 0 TO st.cap - 1 DO e := FAt(st, p); IF e.kind # 0 THEN S.GET(offs + Off(p, 8), x); e.off := x END END;
			st.size := off; st.garbage := 0
		ELSE okc := FALSE; Remove(tmp)
		END;
		Unmap(offs, Pages(MAX(st.cap, 1), 8));
		RETURN okc & (st.fd >= 0)
	END Compact;

	PROCEDURE (st: FileStore) Close*, NEW;
	(** Файл закрывается; хранилищем больше не пользуются. *)
	BEGIN
		Close(st.fd); Unmap(st.tab, Pages(st.cap, SIZE(FRec))); st.tab := 0; st.cap := 0
	END Close;

	PROCEDURE OpenStore* (IN path: ARRAY OF CHAR; OUT res: INTEGER): FileStore;
	(** Открыть или создать файл снимков path.
		Пост: res = ok — хранилище с записями файла (недописанный хвост
		отброшен); res = ioError — NIL. *)
		VAR st: FileStore;
	BEGIN
		res := ioError;
		NEW(st); NEW(st.names, 8); NEW(st.wb, 4096); st.minGarbage := 1000000H;
		NEW(st.path, LEN(path$) + 1); st.path^ := path$;
		st.fd := OpenFile(path, FALSE); IF st.fd < 0 THEN RETURN NIL END;
		IF ~GrowTab(st) THEN Close(st.fd); RETURN NIL END;
		IF ~Load(st) & ~st.Compact() THEN st.Close; RETURN NIL END;
		res := ok;
		RETURN st
	END OpenStore;

	(* --- FileLog ------------------------------------------------------------------ *)

	PROCEDURE LogHead (VAR b: ARRAY OF BYTE; magic, len: INTEGER; seq: LONGINT; data: S.ADDRESS);
		VAR h: INTEGER;
	BEGIN
		S.PUT(S.ADR(b[0]), magic); S.PUT(S.ADR(b[4]), len); S.PUT(S.ADR(b[8]), seq); S.PUT(S.ADR(b[20]), 0);
		h := Sum(S.ADR(b[4]), 12, -2128831035);
		IF len > 0 THEN h := Sum(data, len, h) END;
		S.PUT(S.ADR(b[16]), h)
	END LogHead;

	PROCEDURE PutBase (fd: INTEGER; base: LONGINT): BOOLEAN;
		VAR b: ARRAY head OF BYTE;
	BEGIN
		LogHead(b, baseMagic, 0, base, 0);
		RETURN WriteAt(fd, 0, S.ADR(b[0]), head)
	END PutBase;

	PROCEDURE PutBatch (fd: INTEGER; off: LONGINT; seq: LONGINT; a: S.ADDRESS; len: INTEGER): BOOLEAN;
		VAR b: ARRAY head OF BYTE; z: ARRAY 8 OF BYTE; i: INTEGER;
	BEGIN
		LogHead(b, logMagic, len, seq, a);
		FOR i := 0 TO 7 DO z[i] := 0 END;
		RETURN WriteAt(fd, off, S.ADR(b[0]), head) & WriteAt(fd, off + head, a, len)
			& ((Pad(len) = len) OR WriteAt(fd, off + head + len, S.ADR(z[0]), Pad(len) - len))
	END PutBatch;

	PROCEDURE ScanLog (l: FileLog; r: VG.LogReader; from: LONGINT; out: INTEGER; OUT whole: BOOLEAN): BOOLEAN;
	(* Проход по файлу: основание и записи по порядку. r # NIL — записи с
	   номером > from отдаются r; out >= 0 — они же переписываются в файл out
	   (после основания from). Пост: base, last, size по целым записям; whole
	   — файл цел до конца. FALSE — r остановил чтение или ошибка записи. *)
		VAR sc: Scan; pos, flen, seq, opos: LONGINT; a: S.ADDRESS; magic, len, h, n: INTEGER; go: BOOLEAN;
	BEGIN
		whole := FALSE; go := TRUE;
		flen := Length(l.fd); IF flen < head THEN l.base := 0; l.last := 0; l.size := 0; RETURN TRUE END;
		sc.fd := l.fd; NEW(sc.buf, 1000000H); sc.beg := 0; sc.n := 0;
		a := At(sc, 0, head); IF a = 0 THEN RETURN TRUE END;
		S.GET(a, magic); S.GET(a + 4, len); S.GET(a + 8, seq); S.GET(a + 16, h);
		IF (magic # baseMagic) OR (Sum(a + 4, 12, -2128831035) # h) & ~(mutNoSum IN mutations) THEN
			l.base := 0; l.last := 0; l.size := 0; RETURN TRUE
		END;
		l.base := seq; l.last := seq; pos := head; opos := head;
		LOOP
			IF pos + head > flen THEN EXIT END;
			a := At(sc, pos, head); IF a = 0 THEN EXIT END;
			S.GET(a, magic); S.GET(a + 4, len); S.GET(a + 8, seq); S.GET(a + 16, h);
			IF (magic # logMagic) OR (len <= 0) OR (seq # l.last + 1) & ~(mutNoSum IN mutations) THEN EXIT END;
			n := head + Pad(len);
			IF pos + n > flen THEN EXIT END;
			a := At(sc, pos, n); IF a = 0 THEN EXIT END;
			IF (Sum(a + head, len, Sum(a + 4, 12, -2128831035)) # h) & ~(mutNoSum IN mutations) THEN EXIT END;
			IF seq > from THEN
				IF go & (r # NIL) THEN
					Grow(l.wb, len); S.MOVE(a + head, S.ADR(l.wb[0]), len);
					go := r.Batch(seq, l.wb^, len)
				END;
				IF out >= 0 THEN
					IF ~WriteAt(out, opos, a, n) THEN RETURN FALSE END;
					INC(opos, n)
				END
			END;
			l.last := seq; INC(pos, n)
		END;
		l.size := pos; whole := pos = flen;
		RETURN go
	END ScanLog;

	PROCEDURE Rewrite (l: FileLog; base: LONGINT): BOOLEAN;
	(* новый файл: основание base и целые записи после него; rename поверх *)
		VAR tmp: POINTER TO ARRAY OF CHAR; fd: INTEGER; whole, okw: BOOLEAN; last: LONGINT;
	BEGIN
		NEW(tmp, LEN(l.path$) + 5); tmp^ := l.path$ + ".new";
		fd := OpenFile(tmp, TRUE); IF fd < 0 THEN RETURN FALSE END;
		IF mutNoTrimBase IN mutations THEN base := 0 END;
		okw := PutBase(fd, base) & ScanLog(l, NIL, base, fd, whole);
		last := l.last;
		okw := okw & (Libc.fsync(fd) = 0);
		Close(fd);
		IF okw & Rename(tmp, l.path) THEN
			SyncDir(l.path); Close(l.fd); l.fd := OpenFile(l.path, FALSE);
			IF l.fd < 0 THEN RETURN FALSE END;
			l.base := base; IF last < base THEN last := base END; l.last := last; l.size := Length(l.fd);
			RETURN TRUE
		END;
		Remove(tmp);
		RETURN FALSE
	END Rewrite;

	PROCEDURE (l: FileLog) Append* (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN;
	BEGIN
		ASSERT((len > 0) & (len <= LEN(b)), 20); ASSERT(l.fd >= 0, 21);
		seq := l.last + 1;
		IF ~PutBatch(l.fd, l.size, seq, S.ADR(b[0]), len) OR (Libc.fdatasync(l.fd) # 0) THEN RETURN FALSE END;
		l.last := seq; INC(l.size, head + Pad(len));
		RETURN TRUE
	END Append;

	PROCEDURE (l: FileLog) Read* (r: VG.LogReader): BOOLEAN;
		VAR whole: BOOLEAN; size, last: LONGINT;
	BEGIN
		ASSERT(r # NIL, 20); ASSERT(l.fd >= 0, 21);
		size := l.size; last := l.last;
		IF ~ScanLog(l, r, l.base, -1, whole) THEN l.size := size; l.last := last; RETURN TRUE END;
		RETURN TRUE
	END Read;

	PROCEDURE (l: FileLog) Trim* (upto: LONGINT): BOOLEAN;
	BEGIN
		IF upto <= l.base THEN RETURN TRUE END;
		IF upto > l.last THEN upto := l.last END;
		RETURN Rewrite(l, upto)
	END Trim;

	PROCEDURE (l: FileLog) Close*, NEW;
	BEGIN
		Close(l.fd)
	END Close;

	PROCEDURE OpenLog* (IN path: ARRAY OF CHAR; OUT res: INTEGER): FileLog;
	(** Открыть или создать журнал пачек path.
		Пост: res = ok — журнал, недописанный хвост отброшен (перепись
		файла); res = ioError — NIL. *)
		VAR l: FileLog; whole: BOOLEAN;
	BEGIN
		res := ioError;
		NEW(l); NEW(l.wb, 4096); NEW(l.path, LEN(path$) + 1); l.path^ := path$;
		l.fd := OpenFile(path, FALSE); IF l.fd < 0 THEN RETURN NIL END;
		IF Length(l.fd) < head THEN
			IF ~PutBase(l.fd, 0) OR (Libc.fsync(l.fd) # 0) THEN Close(l.fd); RETURN NIL END;
			SyncDir(path); l.base := 0; l.last := 0; l.size := head
		ELSIF ~ScanLog(l, NIL, MAX(LONGINT), -1, whole) THEN Close(l.fd); RETURN NIL
		ELSIF ~whole & ~Rewrite(l, l.base) THEN Close(l.fd); RETURN NIL
		END;
		res := ok;
		RETURN l
	END OpenLog;

	(* --- JournalLog --------------------------------------------------------------- *)

	PROCEDURE (s: Sink) Event (IN m: ActorJournal.Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		IF ~s.r.Batch(m.seq, body, len) THEN s.stop := TRUE; RETURN FALSE END;
		RETURN TRUE
	END Event;

	PROCEDURE (l: JournalLog) Append* (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN;
		VAR m: ActorJournal.Meta; last: LONGINT; res: INTEGER;
	BEGIN
		ASSERT((len > 0) & (len <= LEN(b)), 20);
		last := l.j.Last(l.stream);
		m.seq := last + 1; m.time := 0; m.cause := 0; m.author := "vgrain";
		l.j.Append(l.stream, last, m, b, len, res);
		seq := last + 1;
		RETURN res = ActorJournal.ok
	END Append;

	PROCEDURE (l: JournalLog) Read* (r: VG.LogReader): BOOLEAN;
		VAR seq: LONGINT; data: ActorJournal.Bytes; len, res: INTEGER; sk: Sink;
	BEGIN
		ASSERT(r # NIL, 20);
		l.j.LoadSnapshot(l.stream, seq, data, len, res);
		IF res = ActorJournal.absent THEN seq := 0 ELSIF res # ActorJournal.ok THEN RETURN FALSE END;
		NEW(sk); sk.r := r;
		l.j.Read(l.stream, seq + 1, sk, res);
		RETURN res = ActorJournal.ok
	END Read;

	PROCEDURE (l: JournalLog) Trim* (upto: LONGINT): BOOLEAN;
		VAR res: INTEGER; z: ARRAY 1 OF BYTE;
	BEGIN
		IF upto <= 0 THEN RETURN TRUE END;
		l.j.SaveSnapshot(l.stream, upto, z, 0, res);
		RETURN res = ActorJournal.ok
	END Trim;

	PROCEDURE NewJournalLog* (j: ActorJournal.Journal; IN stream: ARRAY OF CHAR): JournalLog;
	(** Журнал пачек — поток stream журнала j. Пред: j # NIL — 20; stream # "" — 21. *)
		VAR l: JournalLog;
	BEGIN
		ASSERT(j # NIL, 20); ASSERT(stream # "", 21);
		NEW(l); l.j := j; l.stream := stream$;
		RETURN l
	END NewJournalLog;

END ActorVJournal.
