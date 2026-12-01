MODULE Actor_devVRemindStress;
(** Напоминания виртуальных акторов ActorVRemind: замер и падение процесса.

	Bench — замер (tools/stress-vremind.sh): N напоминаний N акторам
	(вид без хранилища), сроки — равномерно в SPREAD мс начиная через
	START мс; хранилище STORE = mem (MemStore) или file (FileStore в
	каталоге запуска); корзина BUCKET мс, впереди AHEAD корзин. Фазы
	(строки "STRESS mode=vremind …"): reg — регистраций/с, нс на
	регистрацию, байт хранилища на напоминание, входов в памяти, выделений;
	fire (если SPREAD <= 600000) — главный цикл Fire + Run до последнего
	письма: опоздание от срока (среднее, p50, p99, наибольшее, мс), писем/с
	занятого времени, наибольшее число входов в памяти, выделений.

	Crash — работник tools/vremind-crash.sh: хранилище напоминаний
	vremind-crash.store (FileStore) в каталоге запуска, часы стены. FIRST=1 —
	KEYS разовых напоминаний (номер 1) через DELAY + (i MOD 1000) мс и
	периодическое (номер 2, период 700 мс) каждому десятому; затем Flush и
	строка "REG n" в файл STATUS. Каждый запуск пишет "UP", затем крутит
	Fire и ActorV.Run; обработчик на каждое письмо пишет "F ключ номер". *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, Dialog, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VR := ActorVRemind, VJ := ActorVJournal, Sys := Actor_devThreadsLibc;

	CONST histN = 2000;

	TYPE
		Cnt = RECORD (VG.State) got, pad: INTEGER END;

	VAR
		kind: VG.Kind; sample: Cnt; noTemp: VG.NoTemp;
		got: LONGINT;
		hist: ARRAY histN + 1 OF INTEGER;
		statusFd: INTEGER;
		crash: BOOLEAN;

	PROCEDURE Status (IN s: ARRAY OF CHAR);
		VAR u: ARRAY 128 OF SHORTCHAR; i, w: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO u[i] := SHORT(s[i]); INC(i) END; u[i] := 0AX; INC(i);
		w := S.VAL(INTEGER, Libc.write(statusFd, S.ADR(u[0]), i))
	END Status;

	PROCEDURE (VAR s: Cnt) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR late: LONGINT; a, b: ARRAY 24 OF CHAR;
	BEGIN
		WITH m: VR.Reminder DO
			INC(s.got); INC(got);
			IF crash THEN
				Strings.IntToString(self.key, a); Strings.IntToString(m.no, b); Status("F " + a + " " + b)
			ELSE
				late := VR.Now() - m.due; IF late < 0 THEN late := 0 END; IF late > histN THEN late := histN END;
				INC(hist[SHORT(late)])
			END
		ELSE
		END
	END Handle;

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(" "); Console.WriteStr(key); Console.WriteStr("="); Console.WriteStr(s)
	END P;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE GetStr (IN key, def: ARRAY OF CHAR; OUT s: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN s := def$ END
	END GetStr;

	PROCEDURE Nanos (): LONGINT;
		VAR ts: Libc.timespec_t; res: INTEGER; sec: LONGINT;
	BEGIN
		res := Libc.clock_gettime(Libc.CLOCK_MONOTONIC, ts); sec := ts.tv_sec;
		RETURN sec * 1000000000 + ts.tv_nsec
	END Nanos;

	PROCEDURE Key (i: INTEGER): LONGINT;
	BEGIN
		RETURN LONG(i) * 7919 + 13
	END Key;

	PROCEDURE Pct (total: LONGINT; q: INTEGER): INTEGER;
	(* мс, не больше которых опоздали q процентов писем *)
		VAR i: INTEGER; c, want: LONGINT;
	BEGIN
		want := (total * q + 99) DIV 100; c := 0;
		FOR i := 0 TO histN DO INC(c, hist[i]); IF c >= want THEN RETURN i END END;
		RETURN histN
	END Pct;

	PROCEDURE Bench*;
		VAR n, spread, start, bucket, aheadB, i, res, f, k, nearMax: INTEGER; storeName: ARRAY 16 OF CHAR;
			mst: VG.MemStore; fst: VJ.FileStore; st: VG.Store; id: VG.Id; base, now, d, t0, t1, busy, a0, a1, deadline: LONGINT;
			ok: BOOLEAN; sbytes, srecs: LONGINT;
	BEGIN
		n := GetInt("N", 1000000); spread := GetInt("SPREAD", 10000); start := GetInt("START", 2000 + n DIV 100);
		bucket := GetInt("BUCKET", 1000); aheadB := GetInt("AHEAD", 2);
		GetStr("STORE", "mem", storeName);
		VG.RegisterKind("vrbench", sample, noTemp, NIL, kind, res); ASSERT(res = VG.ok, 90);
		IF storeName = "file" THEN
			VJ.Remove("vremind-bench.store");
			fst := VJ.OpenStore("vremind-bench.store", res); ASSERT(res = VJ.ok, 91); st := fst
		ELSE mst := VG.NewMemStore(); st := mst
		END;
		VR.SetWheel(bucket, aheadB); VR.Open(st, NIL);
		f := VR.Fire(-1);
		base := VR.Now() + start;
		a0 := Kernel.AllocCount(); t0 := Nanos();
		FOR i := 0 TO n - 1 DO
			VG.IdOf(kind, Key(i), id);
			d := base + LONG(spread) * i DIV n - VR.Now(); IF d < 0 THEN d := 0 END;
			ok := VR.Register(id, 1, d, 0); ASSERT(ok, 92)
		END;
		t1 := Nanos(); a1 := Kernel.AllocCount();
		ok := VR.Flush();
		IF fst # NIL THEN sbytes := fst.size; srecs := fst.count ELSE sbytes := mst.bytes; srecs := mst.count END;
		Console.WriteStr("STRESS mode=vremind store="); Console.WriteStr(storeName); P("n", n); P("spread", spread); P("bucket", bucket);
		Console.WriteStr(" phase=reg"); P("perSec", LONG(n) * 1000000000 DIV MAX(t1 - t0, 1)); P("ns", (t1 - t0) DIV n);
		P("storeBytes", sbytes); P("storeRecs", srecs); P("bytesPer", sbytes DIV n); P("near", VR.Near()); P("allocs", a1 - a0);
		Console.WriteLn;
		f := VR.Fire(-1); k := ActorV.Run(-1);
		Console.WriteStr("STRESS mode=vremind store="); Console.WriteStr(storeName); P("n", n);
		Console.WriteStr(" phase=near"); P("near", VR.Near()); P("loaded", VR.loaded); Console.WriteLn;
		IF spread > 600000 THEN RETURN END;
		busy := 0; nearMax := 0; got := 0; deadline := VR.Now() + start + spread + 60000;
		a0 := Kernel.AllocCount();
		WHILE (got < n) & (VR.Now() < deadline) DO
			t0 := Nanos(); f := VR.Fire(-1); k := ActorV.Run(-1); t1 := Nanos();
			IF f > 0 THEN INC(busy, t1 - t0) END;
			IF VR.Near() > nearMax THEN nearMax := VR.Near() END;
			IF f = 0 THEN res := Sys.usleep(200) END
		END;
		f := VR.Fire(-1); a1 := Kernel.AllocCount();
		Console.WriteStr("STRESS mode=vremind store="); Console.WriteStr(storeName); P("n", n); P("spread", spread); P("bucket", bucket);
		Console.WriteStr(" phase=fire"); P("got", got); P("fired", VR.fired);
		P("lateAvg", VR.lateSum DIV MAX(VR.fired, 1)); P("p50", Pct(got, 50)); P("p99", Pct(got, 99)); P("lateMax", VR.lateMax);
		P("perSecBusy", got * 1000000000 DIV MAX(busy, 1)); P("nearMax", nearMax); P("stale", VR.stale); P("allocs", a1 - a0);
		Console.WriteLn;
		VR.Close;
		IF fst # NIL THEN fst.Close; VJ.Remove("vremind-bench.store") END
	END Bench;

	PROCEDURE Crash*;
		VAR keys, delay, first, i, res, f, k: INTEGER; st: VJ.FileStore; id: VG.Id; ok: BOOLEAN;
			s: ARRAY 512 OF CHAR; t: ARRAY 32 OF CHAR; u: ARRAY 1024 OF SHORTCHAR;
	BEGIN
		crash := TRUE;
		keys := GetInt("KEYS", 10000); delay := GetInt("DELAY", 3000); first := GetInt("FIRST", 0);
		GetStr("STATUS", "vremind-crash.status", s);
		u := SHORT(s$); statusFd := Libc.open(u, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_APPEND + Libc.O_CLOEXEC, {7, 8});
		st := VJ.OpenStore("vremind-crash.store", res); ASSERT(res = VJ.ok, 91);
		VG.RegisterKind("crashacc", sample, noTemp, NIL, kind, res); ASSERT(res = VG.ok, 92);
		VR.Open(st, NIL);
		IF first = 1 THEN
			FOR i := 0 TO keys - 1 DO
				VG.IdOf(kind, i, id);
				ok := VR.Register(id, 1, delay + i MOD 1000, 0); ASSERT(ok, 93);
				IF i MOD 10 = 0 THEN ok := VR.Register(id, 2, delay, 700); ASSERT(ok, 94) END
			END;
			ok := VR.Flush(); ASSERT(ok, 95);
			Strings.IntToString(keys, t); Status("REG " + t)
		END;
		Status("UP");
		LOOP
			f := VR.Fire(-1); k := ActorV.Run(-1);
			IF f = 0 THEN res := Sys.usleep(1000) END
		END
	END Crash;

END Actor_devVRemindStress.
