MODULE Actor_devVAntsStress;
(** Стресс-тест муравьёв на виртуальных акторах (Actor_devVAnts): сколько
	муравьёв держит процесс под пределом памяти. Одна ступень — один
	процесс (tools/stress-vants.sh); строки "STRESS mode=… n=… phase=…".
	Модуль SYSTEM не импортирует.

	Параметры: --MODE=mem|disk, --N (муравьёв; создаётся не больше, чем
	пускает мягкий предел), --ACTIVE (disk: муравьёв в памяти разом),
	--ROUNDS, --GCROUNDS, --SOFTMB (мягкий предел резидентной памяти),
	--SIDE (сторона поля), --STORE (файл FileStore для disk), --CHECK=1
	(сверка состояний после обходов).

	Мягкий предел: перед каждой пачкой (миллион или ACTIVE муравьёв)
	резидентная память плюс прирост пачки по уже измеренному байту на
	муравья плюс удвоение таблиц, которое случится в пачке (таблица
	«ключ → ячейка» ActorVGrain — 16 байт на место, указатель FileStore —
	24 байта на место; при удвоении старая и новая живут разом), не
	должны превысить SOFTMB; иначе создание останавливается (stop=limit).

	mem — все муравьи в памяти (вид без хранилища):
		gc0	пауза сборки до муравьёв;
		create	первый ход каждого (подъём и ход), байт на муравья;
		gc	пауза при всех муравьях;
		round	обход: письмо Go каждому и Evaporate — ходов в секунду;
		allocs	объектов кучи за обходы (без печати);
		done	ok=1 — ходы сошлись (и состояния при CHECK=1).
	disk — муравьи в FileStore, в памяти доля ACTIVE:
		fill	пачками по ACTIVE: подъём, ход, выгрузка (снимок в файл);
		gc	пауза;
		wake	ход каждому из ACTIVE первых — подъём из файла;
		round	обходы ACTIVE поднятых — ходов в секунду;
		pass	выгрузка ACTIVE в файл;
		allocs, done — как в mem. *)

	IMPORT Kernel, Console, Strings, Dialog, ActorV, VG := ActorVGrain, VJ := ActorVJournal,
		A := Actor_devVAnts, Stress := Actor_devStress;

	CONST batchMem = 1000000; mb = 1048576;

	VAR
		mode: ARRAY 8 OF CHAR;
		n, created, active, rounds, gcRounds, softMb, sideCells: INTEGER;
		check, good: BOOLEAN;
		printAllocs: LONGINT;
		vgCap, fsCap: LONGINT;	(* предсказанная ёмкость таблиц: как у ActorVGrain и FileStore *)
		store: VJ.FileStore;

	PROCEDURE W (IN s: ARRAY OF CHAR);
		VAR a: LONGINT;
	BEGIN
		a := Kernel.AllocCount(); Console.WriteStr(s); INC(printAllocs, Kernel.AllocCount() - a)
	END W;

	PROCEDURE Ln;
		VAR a: LONGINT;
	BEGIN
		a := Kernel.AllocCount(); Console.WriteLn; INC(printAllocs, Kernel.AllocCount() - a)
	END Ln;

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR; a: LONGINT;
	BEGIN
		a := Kernel.AllocCount(); Strings.IntToString(x, s); INC(printAllocs, Kernel.AllocCount() - a);
		W(" "); W(key); W("="); W(s)
	END P;

	PROCEDURE Head (IN phase: ARRAY OF CHAR);
	BEGIN
		W("STRESS mode=vants-"); W(mode); P("n", n); W(" phase="); W(phase)
	END Head;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE PerSec (count, ns: LONGINT): LONGINT;
	BEGIN
		IF ns <= 0 THEN RETURN 0 END;
		RETURN count * 1000000000 DIV ns
	END PerSec;

	PROCEDURE Collect (IN phase: ARRAY OF CHAR);
		VAR r: INTEGER; t, fast, full: LONGINT;
	BEGIN
		Kernel.Collect;
		FOR r := 1 TO gcRounds DO
			t := Stress.Now(); Kernel.FastCollect; fast := Stress.Now() - t;
			t := Stress.Now(); Kernel.Collect; full := Stress.Now() - t;
			Head(phase); P("fastUs", fast DIV 1000); P("fullUs", full DIV 1000); Ln
		END
	END Collect;

	PROCEDURE Grow (VAR cap: LONGINT; count: LONGINT; entry: INTEGER): LONGINT;
	(* ёмкость таблицы после count записей (удвоение при 2 * count > cap);
	   результат — наибольший разовый прирост памяти, байт *)
		VAR extra: LONGINT;
	BEGIN
		extra := 0;
		WHILE 2 * count > cap DO cap := 2 * cap; extra := MAX(extra, cap * entry) END;
		RETURN extra
	END Grow;

	PROCEDURE Fits (rssKb, perAnt, batch, liveAfter, storedAfter: LONGINT): BOOLEAN;
	(* мягкий предел: пачка и удвоения таблиц помещаются *)
		VAR need, c: LONGINT;
	BEGIN
		need := rssKb * 1024 + batch * perAnt;
		c := vgCap; INC(need, Grow(c, liveAfter, 16));
		c := fsCap; INC(need, Grow(c, storedAfter, 24));
		RETURN need DIV mb < softMb
	END Fits;

	PROCEDURE Rounds (from, to: INTEGER);
		VAR r, k: INTEGER; t0, ns, m0: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			m0 := A.moves; t0 := Stress.Now();
			k := A.Wake(from, to, r); A.Evaporate;
			ns := Stress.Now() - t0;
			IF A.moves - m0 # to - from THEN good := FALSE END;
			Head("round"); P("ants", to - from); P("ms", ns DIV 1000000);
			P("nsPerMove", ns DIV MAX(1, to - from)); P("movesPerSec", PerSec(to - from, ns));
			P("brought", A.brought); Ln
		END
	END Rounds;

	PROCEDURE Check (from, to: INTEGER; perAnt: LONGINT);
		VAR up, outside: INTEGER; steps, got: LONGINT;
	BEGIN
		A.Sums(from, to, up, steps, got, outside);
		IF (up # to - from) OR (outside # 0) OR (steps # LONG(to - from) * perAnt) THEN good := FALSE END;
		Head("check"); P("up", up); P("steps", steps); P("want", LONG(to - from) * perAnt); P("outside", outside); Ln
	END Check;

	PROCEDURE MemMode;
		VAR b, k: INTEGER; x, t0, ns, rss0, heap0, per, a0, a1, p0, p1: LONGINT; lim: BOOLEAN;
	BEGIN
		rss0 := Stress.RssKb(); heap0 := Kernel.Used();
		created := 0; per := 160; lim := FALSE;
		t0 := Stress.Now();
		WHILE (created < n) & ~lim DO
			b := MIN(batchMem, n - created);
			IF Fits(Stress.RssKb(), per, b, created + b, 0) THEN
				k := A.Wake(created, created + b, 0);
				INC(created, b); x := Grow(vgCap, created, 16);
				per := MAX(100, (Stress.RssKb() - rss0) * 1024 DIV created);
				IF created MOD 10000000 = 0 THEN
					Head("progress"); P("created", created); P("rssMb", Stress.RssKb() DIV 1024);
					P("sec", (Stress.Now() - t0) DIV 1000000000); Ln
				END
			ELSE lim := TRUE
			END
		END;
		ns := Stress.Now() - t0;
		IF (A.kind.active # created) OR (A.refused # 0) THEN good := FALSE END;
		Head("create"); P("created", created); P("active", A.kind.active);
		IF lim THEN W(" stop=limit") ELSE W(" stop=n") END;
		P("ms", ns DIV 1000000); P("nsPerAnt", ns DIV MAX(1, created));
		P("rssMb", Stress.RssKb() DIV 1024); P("bytesPerAnt", (Stress.RssKb() - rss0) * 1024 DIV MAX(1, created));
		P("heapGrowMb", (Kernel.Used() - heap0) DIV mb); P("softMb", softMb); Ln;
		Collect("gc");
		a0 := Kernel.AllocCount(); p0 := printAllocs;
		Rounds(0, created);
		a1 := Kernel.AllocCount(); p1 := printAllocs;
		Head("allocs"); P("objects", a1 - a0 - (p1 - p0)); P("moves", LONG(created) * rounds);
		P("printObjects", p1 - p0); Ln;
		IF A.moves # LONG(created) * (1 + rounds) THEN good := FALSE END;
		IF check THEN Check(0, created, 1 + rounds) END
	END MemMode;

	PROCEDURE DiskMode;
		VAR b, k, res: INTEGER; x, t0, ns, rss0, per, a0, a1, p0, p1, l0: LONGINT; lim: BOOLEAN; path: ARRAY 256 OF CHAR;
	BEGIN
		Dialog.GetPar("STORE", path, res); IF (res # 0) OR (path = "") THEN path := "vants-store.dat" END;
		VJ.Remove(path);
		store := VJ.OpenStore(path, res); ASSERT(res = VJ.ok, 100);
		A.Init(sideCells, store, res); ASSERT(res = VG.ok, 101);
		rss0 := Stress.RssKb();
		created := 0; per := 160; lim := FALSE;
		t0 := Stress.Now();
		WHILE (created < n) & ~lim DO
			b := MIN(active, n - created);
			IF Fits(Stress.RssKb(), per, b, b, created + b) THEN
				k := A.Wake(created, created + b, 0);
				k := VG.Tick(A.kind, -1); k := ActorV.Run(-1);
				IF A.kind.active # 0 THEN good := FALSE END;
				INC(created, b);
				x := Grow(vgCap, b, 16); x := Grow(fsCap, created, 24);
				IF created MOD (10 * active) = 0 THEN
					Head("progress"); P("created", created); P("rssMb", Stress.RssKb() DIV 1024);
					P("diskMb", store.size DIV mb); P("sec", (Stress.Now() - t0) DIV 1000000000); Ln
				END
			ELSE lim := TRUE
			END
		END;
		ns := Stress.Now() - t0;
		IF (store.count < created) OR (A.refused # 0) THEN good := FALSE END;
		Head("fill"); P("created", created); P("stored", store.count); P("active", active);
		IF lim THEN W(" stop=limit") ELSE W(" stop=n") END;
		P("ms", ns DIV 1000000); P("nsPerAnt", ns DIV MAX(1, created));
		P("rssMb", Stress.RssKb() DIV 1024); P("bytesPerAnt", (Stress.RssKb() - rss0) * 1024 DIV MAX(1, created));
		P("diskMb", store.size DIV mb); P("diskBytesPerAnt", store.size DIV MAX(1, created)); P("softMb", softMb); Ln;
		Collect("gc");
		b := MIN(active, created);
		a0 := Kernel.AllocCount(); p0 := printAllocs;
		l0 := A.kind.loads; t0 := Stress.Now();
		k := A.Wake(0, b, 0);
		ns := Stress.Now() - t0;
		IF A.kind.loads - l0 # b THEN good := FALSE END;
		Head("wake"); P("ants", b); P("loads", A.kind.loads - l0); P("ms", ns DIV 1000000);
		P("nsPerAnt", ns DIV MAX(1, b)); P("perSec", PerSec(b, ns)); P("rssMb", Stress.RssKb() DIV 1024); Ln;
		Rounds(0, b);
		IF check THEN Check(0, b, 2 + rounds) END;
		t0 := Stress.Now();
		k := VG.Tick(A.kind, -1); k := ActorV.Run(-1);
		ns := Stress.Now() - t0;
		IF A.kind.active # 0 THEN good := FALSE END;
		Head("pass"); P("ants", b); P("ms", ns DIV 1000000); P("nsPerAnt", ns DIV MAX(1, b));
		P("perSec", PerSec(b, ns)); P("diskMb", store.size DIV mb); Ln;
		a1 := Kernel.AllocCount(); p1 := printAllocs;
		Head("allocs"); P("objects", a1 - a0 - (p1 - p0)); P("moves", LONG(b) * (1 + rounds));
		P("printObjects", p1 - p0); Ln;
		IF A.moves # LONG(created) + LONG(b) * (1 + rounds) THEN good := FALSE END;
		store.Close; VJ.Remove(path)
	END DiskMode;

	PROCEDURE Run*;
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar("MODE", mode, res); IF (res # 0) OR (mode = "") THEN mode := "mem" END;
		n := GetInt("N", 1000000); ASSERT(n > 0, 20);
		active := GetInt("ACTIVE", 1000000); ASSERT(active > 0, 21);
		rounds := GetInt("ROUNDS", 3); gcRounds := GetInt("GCROUNDS", 5);
		softMb := GetInt("SOFTMB", 22000); sideCells := GetInt("SIDE", 1024);
		check := GetInt("CHECK", 1) # 0;
		good := TRUE; vgCap := 1024; fsCap := 1024;
		Head("start"); P("softMb", softMb); P("side", sideCells); P("active", active); P("rounds", rounds); Ln;
		Collect("gc0");
		IF mode = "disk" THEN DiskMode
		ELSE
			A.Init(sideCells, NIL, res); ASSERT(res = VG.ok, 102);
			MemMode
		END;
		Collect("gcEnd");
		Head("done"); IF good THEN P("ok", 1) ELSE P("ok", 0) END;
		P("created", created); P("moves", A.moves); P("picked", A.picked); P("brought", A.brought);
		P("refused", A.refused); P("dead", ActorV.dead); P("rssMb", Stress.RssKb() DIV 1024);
		P("heapUsedMb", Kernel.Used() DIV mb); Ln;
		Kernel.Quit(0)
	END Run;

END Actor_devVAntsStress.
