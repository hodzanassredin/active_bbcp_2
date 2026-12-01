MODULE Actor_devZeroProbe;
(** Опыты к docs/zero-alloc-actors.md. Не тест и не часть библиотеки:
	модуль проверяет три утверждения документа и печатает числа.

	Ring — письмо произвольного типа без кучи. Отправитель строит письмо
	на стеке и отдаёт его IN-параметром; Post копирует байты записи и
	адрес описателя типа в кольцо байтов; Take восстанавливает запись
	SYSTEM.THISRECORD и отдаёт её обработчику VAR-параметром. Письмо с
	указателем Post отвергает по описателю типа (Kernel.Type.ptroffs).

	Sizes — зависит ли пауза сборщика от размера объекта.
	Arrays — что дешевле сборщику: миллион объектов с указателем или один
	массив из миллиона записей с указателем.

	Запуск: echo 'Actor_devZeroProbe.All' | tools/run64.sh *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, System_devClock;

	CONST
		head = 16;	(* заголовок письма в кольце: описатель типа, длина записи *)
		ringBytes = 65536;
		rounds = 10000; batch = 1000;	(* 10 млн писем пачками по тысяче *)
		objects = 1000000;

	TYPE
		(** Письмо — запись, а не указатель. *)
		Msg = ABSTRACT RECORD END;

		Ping = RECORD (Msg) n: INTEGER; x: LONGINT END;
		Text = RECORD (Msg) s: ARRAY 40 OF CHAR END;
		WithPtr = RECORD (Msg) p: ANYPTR END;

		Bytes = POINTER TO ARRAY OF BYTE;

		(* Кольцо: записи лежат подряд, каждая — заголовок и байты письма,
		   выровненные на 8. Запись не рвётся на краю: остаток до края
		   закрывает пустая запись с описателем 0. *)
		Ring = RECORD
			b: Bytes;
			rd, wr, used: INTEGER
		END;

		(* то же письмо объектом кучи: нынешний путь ActorCore *)
		PMsg = POINTER TO ABSTRACT RECORD END;
		PPing = POINTER TO RECORD (PMsg) n: INTEGER; x: LONGINT END;

		Small = POINTER TO RECORD next: Small; a: INTEGER END;	(* 16 байт *)
		Mid = POINTER TO RECORD next: Mid; pad: ARRAY 500 OF BYTE END;
		Big = POINTER TO RECORD next: Big; pad: ARRAY 950 OF BYTE END;
		Many = POINTER TO RECORD next: Many; p: ARRAY 20 OF ANYPTR; pad: ARRAY 780 OF BYTE END;	(* как Context: 21 указатель *)

		Leaf = POINTER TO RECORD a: INTEGER END;
		Cell = RECORD p: Leaf; a, b, c: INTEGER END;	(* запись с указателем *)
		Obj = POINTER TO RECORD next: Obj; c: Cell END;
		Cells = POINTER TO ARRAY OF Cell;
		Plain = RECORD a, b, c, d, e, f: INTEGER END;	(* запись без указателей *)
		Plains = POINTER TO ARRAY OF Plain;

	VAR
		ring: Ring;
		sum: LONGINT; texts, others: INTEGER;
		pring: ARRAY 1024 OF PMsg;

	PROCEDURE W (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s)
	END W;

	PROCEDURE N (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(s)
	END N;

	(* --- письмо в кольце байтов -------------------------------------------- *)

	PROCEDURE Post (VAR r: Ring; IN m: Msg): BOOLEAN;
	(* Пост: TRUE — копия m в кольце; FALSE — в типе m есть указатель или
	   в кольце нет места. Кучу не трогает. *)
		VAR t: Kernel.Type; need, tail: INTEGER; a: S.ADDRESS;
	BEGIN
		t := Kernel.TypeOf(m);
		IF (t.ptroffs[0] >= 0) OR (t.ptroffs[1] >= 0) THEN RETURN FALSE END;
		need := head + (t.size + 7) DIV 8 * 8;
		tail := LEN(r.b^) - r.wr;
		IF tail < need THEN	(* запись не рвём: остаток закрываем пустой *)
			IF r.used + tail + need > LEN(r.b^) THEN RETURN FALSE END;
			a := S.ADR(r.b[r.wr]); S.PUT(a, S.VAL(S.ADDRESS, 0)); S.PUT(a + 8, tail);
			INC(r.used, tail); r.wr := 0
		ELSIF r.used + need > LEN(r.b^) THEN RETURN FALSE
		END;
		a := S.ADR(r.b[r.wr]);
		S.PUT(a, S.VAL(S.ADDRESS, t)); S.PUT(a + 8, need);
		S.MOVE(S.ADR(m), a + head, t.size);
		INC(r.wr, need); IF r.wr = LEN(r.b^) THEN r.wr := 0 END;
		INC(r.used, need);
		RETURN TRUE
	END Post;

	PROCEDURE Receive (VAR m: Msg);
	(* Обработчик: тип письма узнаётся охраной WITH, как у письма-указателя. *)
	BEGIN
		WITH m: Ping DO INC(sum, m.n + m.x)
		| m: Text DO IF m.s = "привет" THEN INC(texts) END
		ELSE INC(others)
		END
	END Receive;

	PROCEDURE Take (VAR r: Ring): BOOLEAN;
	(* Пост: TRUE — первое письмо кольца отдано в Receive и снято. *)
		VAR a, t: S.ADDRESS; need: INTEGER;
	BEGIN
		LOOP
			IF r.used = 0 THEN RETURN FALSE END;
			a := S.ADR(r.b[r.rd]); S.GET(a, t); S.GET(a + 8, need);
			INC(r.rd, need); IF r.rd = LEN(r.b^) THEN r.rd := 0 END;
			DEC(r.used, need);
			IF t # 0 THEN EXIT END
		END;
		Receive(S.THISRECORD(a + head, t));
		RETURN TRUE
	END Take;

	PROCEDURE RingRun* ;
	(** Десять миллионов писем двух типов через кольцо и столько же писем-
		объектов кучи через кольцо указателей. *)
		VAR p: Ping; tx: Text; bad: WithPtr; i, j: INTEGER; t0, ns, a0: LONGINT; ok: BOOLEAN;
			q: PPing; psum: LONGINT;
	BEGIN
		NEW(ring.b, ringBytes); ring.rd := 0; ring.wr := 0; ring.used := 0;
		sum := 0; texts := 0; others := 0;
		ok := Post(ring, bad);
		W("PROBE ring pointer-message refused="); IF ok THEN W("NO") ELSE W("yes") END; Console.WriteLn;
		tx.s := "привет";
		a0 := Kernel.AllocCount(); t0 := System_devClock.now();
		FOR i := 1 TO rounds DO
			FOR j := 1 TO batch DO
				IF j MOD 10 = 0 THEN ok := Post(ring, tx)
				ELSE p.n := j; p.x := i; ok := Post(ring, p)
				END;
				ASSERT(ok, 100)
			END;
			WHILE Take(ring) DO END
		END;
		ns := System_devClock.now() - t0;
		W("PROBE ring msgs="); N(rounds * batch); W(" nsPerMsg="); N(ns DIV (rounds * batch));
		W(" allocs="); N(Kernel.AllocCount() - a0);
		W(" sum="); N(sum); W(" texts="); N(texts); W(" others="); N(others); Console.WriteLn;

		psum := 0;
		a0 := Kernel.AllocCount(); t0 := System_devClock.now();
		FOR i := 1 TO rounds DO
			FOR j := 0 TO batch - 1 DO NEW(q); q.n := j + 1; q.x := i; pring[j] := q END;
			FOR j := 0 TO batch - 1 DO
				INC(psum, pring[j](PPing).n + pring[j](PPing).x);
				pring[j] := NIL
			END
		END;
		ns := System_devClock.now() - t0;
		W("PROBE heap msgs="); N(rounds * batch); W(" nsPerMsg="); N(ns DIV (rounds * batch));
		W(" allocs="); N(Kernel.AllocCount() - a0);
		W(" sum="); N(psum); Console.WriteLn;
		ring.b := NIL
	END RingRun;

	(* --- пауза сборщика ----------------------------------------------------- *)

	PROCEDURE Pause (): LONGINT;
	(* Пост: наименьшее из пяти времён Kernel.Collect, мкс. *)
		VAR i: INTEGER; t0, d, best: LONGINT;
	BEGIN
		best := MAX(LONGINT);
		FOR i := 1 TO 5 DO
			t0 := System_devClock.now(); Kernel.Collect; d := System_devClock.now() - t0;
			IF d < best THEN best := d END
		END;
		RETURN best DIV 1000
	END Pause;

	PROCEDURE Line (IN what: ARRAY OF CHAR; base: LONGINT);
		VAR p: LONGINT;
	BEGIN
		p := Pause();
		W("PROBE gc "); W(what); W(" pauseUs="); N(p); W(" overBaseUs="); N(p - base);
		W(" heapMB="); N(Kernel.Allocated() DIV 1048576); Console.WriteLn
	END Line;

	PROCEDURE Sizes* ;
	(** Миллион объектов по 16, 512, 960 байт и 960 байт с 21 указателем. *)
		VAR s, s1: Small; m, m1: Mid; b, b1: Big; y, y1: Many; i, k: INTEGER; base: LONGINT;
	BEGIN
		base := Pause(); W("PROBE gc base pauseUs="); N(base); Console.WriteLn;
		s := NIL; FOR i := 1 TO objects DO NEW(s1); s1.next := s; s := s1 END;
		Line("1M x 16 bytes, 1 pointer", base); s := NIL; s1 := NIL;
		m := NIL; FOR i := 1 TO objects DO NEW(m1); m1.next := m; m := m1 END;
		Line("1M x 512 bytes, 1 pointer", base); m := NIL; m1 := NIL;
		b := NIL; FOR i := 1 TO objects DO NEW(b1); b1.next := b; b := b1 END;
		Line("1M x 960 bytes, 1 pointer", base); b := NIL; b1 := NIL;
		y := NIL; FOR i := 1 TO objects DO NEW(y1); y1.next := y; y := y1 END;
		Line("1M x 960 bytes, 21 pointers (20 NIL)", base);
		y1 := y; WHILE y1 # NIL DO FOR k := 0 TO 19 DO y1.p[k] := y END; y1 := y1.next END;
		Line("1M x 960 bytes, 21 pointers (20 to one object)", base);
		y := NIL; y1 := NIL
	END Sizes;

	PROCEDURE Arrays* ;
	(** Миллион записей с указателем: объектами кучи и одним массивом. *)
		VAR o, o1: Obj; c: Cells; pl: Plains; leaf: Leaf; i: INTEGER; base: LONGINT;
	BEGIN
		base := Pause(); W("PROBE gc base pauseUs="); N(base); Console.WriteLn;
		NEW(leaf);
		o := NIL; FOR i := 1 TO objects DO NEW(o1); o1.next := o; o1.c.p := leaf; o := o1 END;
		Line("1M objects, each a record with a pointer", base); o := NIL; o1 := NIL;
		NEW(c, objects); FOR i := 0 TO objects - 1 DO c[i].p := leaf END;
		Line("one array of 1M records with a pointer", base);
		FOR i := 0 TO objects - 1 DO NEW(c[i].p) END;
		Line("one array of 1M records, each pointing to its own object", base); c := NIL;
		NEW(pl, objects);
		Line("one array of 1M records without pointers", base); pl := NIL
	END Arrays;

	PROCEDURE All* ;
	BEGIN
		RingRun; Sizes; Arrays
	END All;

END Actor_devZeroProbe.
