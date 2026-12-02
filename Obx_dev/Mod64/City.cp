MODULE Obx_devCity;
(** Тесты ObxCity (город и эпидемия на виртуальных акторах). SYSTEM — только
	чтобы прочитать переменную среды CITY_MUT (номер порчи ObxCity.mutations
	на весь прогон) и VGRAIN_MUT (порча ActorVGrain.mutations): проверка, что
	тесты порчу ловят.

	Инвариант: жителей столько же каждый час; S + E + I + R равно числу
	жителей (по счётчикам районов и по самим жителям); присутствующих по
	местам столько же, сколько жителей, и в каждом месте — те, у кого оно
	текущее. Прогон с одним зерном даёт один хеш при любой разбивке на Run.
	Эталон: простой последовательный счёт той же модели — массивы жителей и
	мест, час за часом, без акторов и писем: те же состояния жителей и те же
	ряды S, E, I, R по часам, число в число. Выгрузка жителей (idle = 1:
	каждый житель, простоявший час, уходит в хранилище) итог не меняет.
	Час мира выделений не делает. *)

	IMPORT SYSTEM, Kernel, Services, Dialog, Strings, Console, Libc := LinLibc, ActorV, VG := ActorVGrain,
		UnitAssert, City := ObxCity;

	CONST
		goldHash = -79218060922;	(* ObxCity.Do-мира 4 x 4 x 144, зерно 3, через 60 суток (Golden) *)

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		rst-, rsince-, rloc-, rday-, rleg-, rcls, rmove, rdis: Ints;	(* эталон *)
		cntN, cntI: Ints;
		rS-, rE-, rI-, rR-: Ints;	(* ряды эталона по часам *)

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Setup*;
	BEGIN
		City.mutations := EnvMut("CITY_MUT"); VG.mutations := EnvMut("VGRAIN_MUT")
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		City.mutations := {}; VG.mutations := {}; City.Close({})
	END Teardown;

	PROCEDURE Make (side, pd, seed, cases, idle, days: INTEGER);
		VAR res: INTEGER;
	BEGIN
		City.Init(side, pd, seed, cases, idle, days, res); UnitAssert.EqualInt(0, res, "мир создан")
	END Make;

	PROCEDURE Hash (): LONGINT;
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		City.Audit(total, by, h, atPl, badPl);
		RETURN h
	END Hash;

	(* --- эталон: простой последовательный счёт ------------------------------------------ *)

	PROCEDURE NextAt (i: INTEGER): INTEGER;
	(* Час следующей ноги жителя i; день и номер ноги переходят, если в дне ног не осталось; -1 — нет. *)
		VAR h, k, tries: INTEGER;
	BEGIN
		tries := 0;
		LOOP
			IF City.Leg(rcls[i], i, rday[i], rleg[i], h, k) THEN RETURN rday[i] * 24 + h END;
			INC(rday[i]); rleg[i] := 0; INC(tries);
			IF tries > 8 THEN RETURN -1 END
		END
	END NextAt;

	PROCEDURE RefInit*;
	(** Эталон: начальное состояние жителей мира ObxCity (и синтетического, и «карта»). *)
		VAR i, n: INTEGER;
	BEGIN
		n := City.pop;
		NEW(rst, n); NEW(rsince, n); NEW(rloc, n); NEW(rday, n); NEW(rleg, n); NEW(rcls, n); NEW(rmove, n); NEW(rdis, n);
		NEW(cntN, City.nplaces); NEW(cntI, LEN(cntN^));
		NEW(rS, City.days * 24); NEW(rE, City.days * 24); NEW(rI, City.days * 24); NEW(rR, City.days * 24);
		FOR i := 0 TO n - 1 DO
			rcls[i] := City.Class(i); rday[i] := 0; rleg[i] := 0; rsince[i] := 0;
			rloc[i] := City.PlaceCode(i, City.kHome); rdis[i] := -1;
			IF City.IsCase(i) THEN rst[i] := City.sI; rdis[i] := City.Infectious(i, 0) ELSE rst[i] := City.sS END;
			rmove[i] := NextAt(i)
		END
	END RefInit;

	PROCEDURE RefHour* (t: INTEGER);
	(** Эталон: час t простым счётом, без акторов и писем. *)
		VAR i, h, k, p: INTEGER; infect: Ints; c: ARRAY 4 OF INTEGER;
	BEGIN
		FOR i := 0 TO City.pop - 1 DO	(* фаза 1: сроки болезни и ноги распорядка *)
			IF rdis[i] = t THEN
				IF rst[i] = City.sE THEN rst[i] := City.sI; rsince[i] := t; rdis[i] := t + City.Infectious(i, t)
				ELSIF rst[i] = City.sI THEN rst[i] := City.sR; rsince[i] := t; rdis[i] := -1
				END
			END;
			IF rmove[i] = t THEN
				IF City.Leg(rcls[i], i, rday[i], rleg[i], h, k) THEN
					IF (k # City.kHome) & (k IN City.closed) THEN k := City.kHome END;
					rloc[i] := City.PlaceCode(i, k); INC(rleg[i])
				END;
				rmove[i] := NextAt(i)
			END
		END;
		FOR i := 0 TO LEN(cntN^) - 1 DO cntN[i] := 0; cntI[i] := 0 END;	(* фаза 2: места и заражение *)
		FOR i := 0 TO City.pop - 1 DO
			INC(cntN[rloc[i]]); IF rst[i] = City.sI THEN INC(cntI[rloc[i]]) END
		END;
		NEW(infect, City.pop);
		FOR i := 0 TO City.pop - 1 DO
			IF (rst[i] = City.sS) & (cntI[rloc[i]] > 0) THEN
				p := City.Prob(City.KindOfCode(rloc[i]), cntI[rloc[i]], cntN[rloc[i]]);
				IF City.Roll(i, t, 1) MOD 1000000 < p THEN infect[i] := 1 END
			END
		END;
		FOR i := 0 TO City.pop - 1 DO
			IF infect[i] = 1 THEN rst[i] := City.sE; rsince[i] := t; rdis[i] := t + City.Latent(i, t) END
		END;
		FOR i := 0 TO 3 DO c[i] := 0 END;
		FOR i := 0 TO City.pop - 1 DO INC(c[rst[i]]) END;
		rS[t] := c[0]; rE[t] := c[1]; rI[t] := c[2]; rR[t] := c[3]
	END RefHour;

	PROCEDURE Reference (hours: INTEGER);
		VAR t: INTEGER;
	BEGIN
		RefInit;
		FOR t := 0 TO hours DO RefHour(t) END
	END Reference;

	PROCEDURE SameAsReference (side, pd, seed, cases, idle, days, hours: INTEGER);
		VAR i, t, n, bad, badSer, st, since, loc, day, leg: INTEGER; peeked: BOOLEAN;
	BEGIN
		Make(side, pd, seed, cases, idle, days);
		n := City.Run(hours);
		Reference(hours);
		badSer := 0;
		FOR t := 0 TO hours DO
			IF (City.serS[t] # rS[t]) OR (City.serE[t] # rE[t]) OR (City.serI[t] # rI[t]) OR (City.serR[t] # rR[t]) THEN
				INC(badSer)
			END
		END;
		UnitAssert.EqualInt(0, badSer, "ряды S, E, I, R по часам — как в последовательном счёте");
		bad := 0;
		FOR i := 0 TO City.pop - 1 DO
			IF City.Peek(i, st, since, loc, day, leg) THEN
				IF (st # rst[i]) OR (since # rsince[i]) OR (loc # rloc[i]) OR (day # rday[i]) OR (leg # rleg[i]) THEN INC(bad) END
			ELSE INC(bad)
			END
		END;
		UnitAssert.EqualInt(0, bad, "каждый житель — в том же состоянии, на том же месте и ноге, что в последовательном счёте")
	END SameAsReference;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE TestKindsRegistered*;
	BEGIN
		Make(3, 24, 1, 2, 0, 5);
		UnitAssert.True((City.persons # NIL) & (City.places # NIL) & (City.districts # NIL) & (City.reports # NIL),
			"четыре вида зарегистрированы: состояния без указателей, раскладка одна на i386 и amd64")
	END TestKindsRegistered;

	PROCEDURE TestPopulationConstant*;
	(* каждый час: жителей столько же, S + E + I + R = N (районы и сами жители), присутствующих по местам столько же *)
		VAR t, n, total, atPl, badPl, s, e, i, r, bad: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		Make(3, 48, 5, 4, 0, 10); bad := 0;
		FOR t := 0 TO 72 DO
			n := City.Run(t);
			City.Counts(s, e, i, r);
			IF s + e + i + r # City.pop THEN INC(bad) END;
			City.Audit(total, by, h, atPl, badPl);
			IF (total # City.pop) OR (by[0] + by[1] + by[2] + by[3] # City.pop) OR (atPl # City.pop) OR (badPl # 0) THEN INC(bad) END;
			IF (by[0] # s) OR (by[1] # e) OR (by[2] # i) OR (by[3] # r) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "каждый час жителей столько же, состояния и места сходятся");
		UnitAssert.EqualInt(0, SHORT(City.stray), "письма Leave и Change всегда находят жителя в месте");
		UnitAssert.EqualInt(0, SHORT(City.refused), "отказов Tell нет")
	END TestPopulationConstant;

	PROCEDURE TestSameSeedSameHash*;
		VAR h1, h2, a, n: LONGINT; k: INTEGER;
	BEGIN
		Make(3, 72, 11, 3, 0, 20); k := City.Run(24 * 10); h1 := Hash();
		Make(3, 72, 11, 3, 0, 20); k := City.Run(24 * 10); h2 := Hash();
		UnitAssert.True(h1 = h2, "два прогона с одним зерном — один хеш");
		Make(3, 72, 12, 3, 0, 20); k := City.Run(24 * 10); a := Hash();
		UnitAssert.True(a # h1, "другое зерно — другой хеш");
		Make(3, 72, 11, 3, 0, 20); k := City.Run(37); k := City.Run(24 * 10); a := Hash();
		UnitAssert.True(a = h1, "часы, разбитые на два Run, дают тот же итог")
	END TestSameSeedSameHash;

	PROCEDURE TestMatchesSequential*;
	(* то же, что простой последовательный счёт: места, письма, напоминания — не меняют итог *)
	BEGIN
		SameAsReference(3, 72, 3, 3, 0, 20, 24 * 14);
		UnitAssert.True(City.infections > 20, "за две недели эпидемия идёт")
	END TestMatchesSequential;

	PROCEDURE TestMatchesSequentialWithClosure*;
	(* закрытые школы и работы меняют распорядок и в акторах, и в эталоне одинаково *)
		VAR res, n, i, bad, st, since, loc, day, leg: INTEGER;
	BEGIN
		City.Init(3, 72, 4, 3, 0, 20, res);
		City.Close({City.kSchool}); n := City.Run(24 * 5);
		City.Close({City.kSchool, City.kWork});	(* закрыто и то, и другое с шестых суток *)
		n := City.Run(24 * 8);
		UnitAssert.True(City.closed = {City.kSchool, City.kWork}, "закрыто");
		RefInit;
		City.Close({City.kSchool});
		FOR i := 0 TO 24 * 5 DO RefHour(i) END;
		City.Close({City.kSchool, City.kWork});
		FOR i := 24 * 5 + 1 TO 24 * 8 DO RefHour(i) END;
		bad := 0;
		FOR i := 0 TO City.pop - 1 DO
			IF City.Peek(i, st, since, loc, day, leg) THEN
				IF (st # rst[i]) OR (since # rsince[i]) OR (loc # rloc[i]) OR (day # rday[i]) OR (leg # rleg[i]) THEN INC(bad) END
			ELSE INC(bad)
			END
		END;
		UnitAssert.EqualInt(0, bad, "житель — как в последовательном счёте и при закрытии")
	END TestMatchesSequentialWithClosure;

	PROCEDURE TestPassivationKeepsResult*;
	(* выгрузка и подъём жителя итог не меняют: idle = 1 выгружает каждого, простоявшего час *)
		VAR h0, h1, h3: LONGINT; k, i, bad: INTEGER; s0, s1: Ints;
	BEGIN
		Make(3, 72, 9, 3, 0, 20); k := City.Run(24 * 12); h0 := Hash();
		NEW(s0, 24 * 13); FOR i := 0 TO 24 * 12 DO s0[i] := City.serI[i] END;
		Make(3, 72, 9, 3, 1, 20); k := City.Run(24 * 12);
		UnitAssert.True(City.persons.passivations > 100, "жителей выгружали");
		UnitAssert.True(City.persons.loads > 100, "и поднимали из снимков");
		bad := 0; FOR i := 0 TO 24 * 12 DO IF s0[i] # City.serI[i] THEN INC(bad) END END;
		UnitAssert.EqualInt(0, bad, "ряд заразных по часам тот же");
		h1 := Hash();
		UnitAssert.True(h1 = h0, "хеш жителей тот же: выгрузка на каждом часу итог не меняет");
		Make(3, 72, 9, 3, 3, 20); k := City.Run(24 * 12); h3 := Hash();
		UnitAssert.True(h3 = h0, "и при выгрузке после трёх часов покоя")
	END TestPassivationKeepsResult;

	PROCEDURE TestScheduleFollowed*;
	(* распорядок идёт напоминаниями: к 9 часам первых суток каждый, кому в 8 часов идти на работу или
	   в школу, там, остальные дома (понедельник) *)
		VAR i, n, bad, st, since, loc, day, leg, h, k, want, moved: INTEGER;
	BEGIN
		Make(3, 72, 6, 3, 0, 5); n := City.Run(9);
		bad := 0; moved := 0;
		FOR i := 0 TO City.pop - 1 DO
			IF City.Leg(City.Class(i), i, 0, 0, h, k) & (h = 8) THEN want := City.PlaceCode(i, k); INC(moved)
			ELSE want := City.PlaceCode(i, City.kHome) END;
			IF ~City.Peek(i, st, since, loc, day, leg) OR (loc # want) THEN INC(bad) END
		END;
		UnitAssert.True(moved > 100, "в понедельник многие идут на работу и в школу");
		UnitAssert.EqualInt(0, bad, "после восьми часов утра жители — на работе и в школе, остальные дома")
	END TestScheduleFollowed;

	PROCEDURE TestClosingChangesSchedule*;
	(* закрытие школ: в школы за неделю не приходит никто, а в открытом городе приходят; работа так же *)
		VAR n: INTEGER; open, shut, shutWork, home0: LONGINT;
	BEGIN
		Make(3, 72, 8, 3, 0, 10); n := City.Run(24 * 7);
		open := City.arrivals[City.kSchool]; home0 := City.arrivals[City.kWork];
		UnitAssert.True((open > 100) & (home0 > 100), "в открытом городе в школы и на работу приходят");
		Make(3, 72, 8, 3, 0, 10); City.Close({City.kSchool}); n := City.Run(24 * 7);
		shut := City.arrivals[City.kSchool];
		UnitAssert.EqualInt(0, SHORT(shut), "школы закрыты: в школы не приходит никто");
		UnitAssert.True(City.arrivals[City.kWork] > 100, "работы открыты");
		Make(3, 72, 8, 3, 0, 10); City.Close({City.kWork}); n := City.Run(24 * 7);
		shutWork := City.arrivals[City.kWork];
		UnitAssert.EqualInt(0, SHORT(shutWork), "работы закрыты: на работу не приходит никто")
	END TestClosingChangesSchedule;

	PROCEDURE TestEpidemicWave*;
	(* кривая как у SIR: заразных сначала мало, потом пик, потом спад; большинство переболело *)
		VAR n, d, t, peak, peakAt, s, e, i, r: INTEGER; downs: INTEGER;
	BEGIN
		Make(4, 144, 3, 6, 2, 100); n := City.Run(24 * 100 - 1);
		peak := 0; peakAt := 0;
		FOR t := 0 TO 24 * 100 - 1 DO IF City.serI[t] > peak THEN peak := City.serI[t]; peakAt := t END END;
		d := peakAt DIV 24;
		UnitAssert.True(peak * 100 DIV City.pop >= 8, "пик не меньше 8 % жителей");
		UnitAssert.True((d >= 25) & (d <= 55), "пик — между 25 и 55 сутками");
		UnitAssert.True(City.serI[24] * 3 < peak, "в начале заразных заметно меньше пика");
		City.Counts(s, e, i, r);
		UnitAssert.True(i * 50 < City.pop, "к концу заразных почти нет");
		UnitAssert.True(r * 100 DIV City.pop >= 60, "большинство переболело");
		UnitAssert.EqualInt(City.pop, s + e + i + r, "жителей столько же");
		downs := 0;
		FOR t := peakAt TO 24 * 100 - 2 DO IF City.serR[t + 1] < City.serR[t] THEN INC(downs) END END;
		UnitAssert.EqualInt(0, downs, "переболевших становится только больше")
	END TestEpidemicWave;

	PROCEDURE Cases (): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO City.pop - 1 DO IF City.IsCase(i) THEN INC(n) END END;
		RETURN n
	END Cases;

	PROCEDURE TestDailyWindows*;
	(* окна районов: новых заражений за сутки; сумма закрытых суток равна заражениям этих суток по рядам *)
		VAR n, d, k, sum, want: INTEGER;
	BEGIN
		Make(3, 72, 3, 3, 0, 40); n := City.Run(24 * 20 + 5);	(* 20 суток закрыты, идут 21-е *)
		sum := 0;
		FOR d := 0 TO 19 DO FOR k := 0 TO City.nd - 1 DO INC(sum, City.daily[d * City.nd + k]) END END;
		want := City.serE[24 * 20 - 1] + City.serI[24 * 20 - 1] + City.serR[24 * 20 - 1] - Cases();
		UnitAssert.True(want > 20, "за двадцать суток заразились многие");
		UnitAssert.EqualInt(want, sum, "сумма окон районов за закрытые сутки — число заражений этих суток");
		UnitAssert.True(City.infections >= want, "счётчик заражений не меньше")
	END TestDailyWindows;

	PROCEDURE TestGoldenHash*;
	(* хеш жителей через 60 суток мира из ObxCity.Do одинаков на i386 и amd64 (целая арифметика) *)
		VAR n: INTEGER; h: LONGINT;
	BEGIN
		Make(4, 144, 3, 6, 0, 100); n := City.Run(24 * 60); h := Hash();
		UnitAssert.True(h = goldHash, "хеш после 60 суток")
	END TestGoldenHash;

	PROCEDURE TestNoAllocationsOnStep*;
	(* после того как все акторы созданы и таблицы хранилища выросли, час мира — без выделений в куче:
	   семь суток подряд. Рост таблицы ключей хранилища напоминаний (каталог кусков) — редкое выделение в
	   его коде, раз в 8 суток этого мира; окно взято между такими ростами. *)
		VAR n: INTEGER; a0: LONGINT;
	BEGIN
		Make(4, 96, 2, 4, 0, 30); n := City.Run(24 * 8 - 1);
		a0 := Kernel.AllocCount();
		n := City.Run(24 * 15 - 1);
		UnitAssert.EqualInt(0, SHORT(Kernel.AllocCount() - a0), "семь суток мира без выделений");
		UnitAssert.True(City.sent > 10000, "письма шли")
	END TestNoAllocationsOnStep;

	PROCEDURE Golden*;
	(** Печатает хеш для TestGoldenHash. *)
		VAR n: INTEGER; h: LONGINT; d: ARRAY 32 OF CHAR;
	BEGIN
		Make(4, 144, 3, 6, 0, 100); n := City.Run(24 * 60); h := Hash();
		Strings.IntToString(h, d); Console.WriteStr("golden "); Console.WriteStr(d); Console.WriteLn
	END Golden;

	PROCEDURE AllocWhere*;
		VAR t, n: INTEGER; a, b: LONGINT; d: ARRAY 24 OF CHAR;
	BEGIN
		Make(4, 96, 2, 4, 0, 30); a := Kernel.AllocCount();
		FOR t := 0 TO 24 * 29 DO
			n := City.Run(t); b := Kernel.AllocCount();
			IF b # a THEN Strings.IntToString(t, d); Console.WriteStr("hour "); Console.WriteStr(d); Strings.IntToString(b - a, d); Console.WriteStr(" +"); Console.WriteStr(d); Console.WriteLn END;
			a := b
		END
	END AllocWhere;

	(* --- замер ---------------------------------------------------------------------- *)

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Put (IN name: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr(" "); Console.WriteStr(name); Console.WriteStr("="); Console.WriteStr(d)
	END Put;

	PROCEDURE Bench*;
	(** Замер на одной нити: --SIDE районов по стороне, --PD жителей в районе (кратно 24), --SEED зерно,
		--CASES заразных в начале, --IDLE часов покоя до выгрузки (0 — не выгружать), --WARM суток разгона,
		--DAYS замеряемых суток. Одна строка CITY ... *)
		VAR side, pd, seed, cases, idle, warm, days, res, n, s, e, i, r: INTEGER; t0, ms, a0, a1, d0, s0, ph: LONGINT;
	BEGIN
		side := GetInt("SIDE", 8); pd := GetInt("PD", 480); seed := GetInt("SEED", 2);
		idle := GetInt("IDLE", 0); warm := GetInt("WARM", 5); days := GetInt("DAYS", 5);
		cases := GetInt("CASES", side * side * pd DIV 400);
		City.Init(side, pd, seed, cases, idle, warm + days + 1, res); ASSERT(res = 0, 100);
		n := City.Run(warm * 24 - 1);
		d0 := City.delivered; s0 := City.sent;
		a0 := Kernel.AllocCount(); t0 := Services.Ticks();
		n := City.Run((warm + days) * 24 - 1);
		ms := Services.Ticks() - t0; a1 := Kernel.AllocCount() - a0;
		IF ms < 1 THEN ms := 1 END;
		City.Counts(s, e, i, r);
		ph := LONG(City.pop) * days * 24;
		Console.WriteStr("CITY");
		Put("residents", City.pop); Put("districts", City.nd); Put("days", days); Put("ms", ms);
		Put("resident_hours_per_s", ph * 1000 DIV ms);
		Put("letters_per_s", (City.sent - s0) * 1000 DIV ms);
		Put("delivered_per_s", (City.delivered - d0) * 1000 DIV ms);
		Put("allocs", a1); Put("infected_now", e + i); Put("recovered", r);
		Put("active", City.persons.active); Put("passivated", City.persons.passivations); Put("loaded", City.persons.loads);
		Put("refused", City.refused); Put("compactions", City.compactions);
		Console.WriteLn
	END Bench;

END Obx_devCity.
