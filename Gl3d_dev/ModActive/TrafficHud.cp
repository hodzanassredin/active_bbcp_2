MODULE Gl3d_devTrafficHud;
(** Консольный прогон окна жителей без окна: путь Gl3dTrafficGui.Residents (автобусы и пешеходы, Prepare(START), шаги из Gl3dTraffic.Sim
	на нитях) и раз в STEP модельных минут — строки табло (Gl3dTraffic.HudLines) и сверка сумм в консоль. Параметры командной строки: CARS (8000),
	HALF (0 — весь город), THREADS (8), START (7), HOURS (3), STEP (10). Проверка сумм табло на полном городе (docs/traffic.md). *)

	IMPORT Console, Strings, ActorV, T := ObxTraffic, Ped := ObxTrafficPed, View := Gl3dTraffic, City := ObxCity, TC := ObxTrafficCity;

	PROCEDURE Line (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s); Console.WriteLn
	END Line;

	PROCEDURE Time;
		VAR sec: INTEGER; s: ARRAY 16 OF CHAR;
	BEGIN
		sec := (T.startTod + T.tick DIV 4) MOD 86400;
		s := "== 00:00:00"; s[3] := CHR(48 + sec DIV 36000); s[4] := CHR(48 + sec DIV 3600 MOD 10);
		s[6] := CHR(48 + sec DIV 60 MOD 60 DIV 10); s[7] := CHR(48 + sec DIV 60 MOD 10); s[9] := CHR(48 + sec MOD 60 DIV 10); s[10] := CHR(48 + sec MOD 10);
		Line(s)
	END Time;

	PROCEDURE Sums;
	(* Сверка сумм табло: жители и машины. *)
		VAR c: T.Census; drv, st, bg, pk, parts: INTEGER; s: ARRAY 400 OF CHAR; num: ARRAY 24 OF CHAR;
	BEGIN
		T.residents(c); T.Fleet(drv, st, bg, pk);
		parts := c.asleep + c.home + c.work + c.school + c.shop + c.walk + c.waitBus + c.onBus + c.waitCar + c.inCar;
		s := "СВЕРКА жители "; Strings.IntToString(parts, num); s := s + num; s := s + " из "; Strings.IntToString(c.total, num); s := s + num;
		s := s + ", машины "; Strings.IntToString(drv + st + bg + pk, num); s := s + num; s := s + " из "; Strings.IntToString(T.nPriv, num); s := s + num;
		s := s + ", в машине - с жителем "; Strings.IntToString(c.inCar - drv - st, num); s := s + num;
		s := s + ", пешком - (идут + дошли + приехали) "; Strings.IntToString(c.walk - Ped.active - TC.fnCount - T.Arrivals(), num); s := s + num;
		s := s + ", автобусом "; Strings.IntToString(TC.byBus, num); s := s + num; s := s + " из "; Strings.IntToString(TC.ordered, num); s := s + num;
		IF (parts = c.total) & (drv + st + bg + pk = T.nPriv) & (c.inCar = drv + st) & (bg = 0) THEN s := s + " ОК" ELSE s := s + " НЕ СХОДИТСЯ" END;
		Line(s)
	END Sums;

	PROCEDURE Probe*;
		VAR res, threads, start, hours, step, next, last, i: INTEGER; s, num: ARRAY 64 OF CHAR; h: View.HudText;
	BEGIN
		TC.SetPopScale(100); TC.Transit(TRUE); TC.SetShares(600, 300, 500, 1200);
		TC.Open(1, 5, View.Par("CARS", 8000), 2, 30, View.Par("HALF", 0), res);
		IF res # 0 THEN Strings.IntToString(res, num); s := "Gl3d_devTrafficHud: Open, код "; s := s + num; Line(s); RETURN END;
		start := View.Par("START", 7); hours := View.Par("HOURS", 3); step := View.Par("STEP", 10) * 240;
		TC.Prepare(start, 0);
		threads := View.Par("THREADS", 8);
		IF (threads > 0) & ~View.StartThreads(threads) THEN Line("Gl3d_devTrafficHud: нити не запущены") END;
		View.SetSpeed(3);
		next := T.tick; last := T.tick + hours * 14400;
		WHILE T.tick < last DO
			IF View.Sim(0.25, TRUE) THEN END;
			IF T.Idle() & (T.tick >= next) THEN
				View.HudRefresh; View.HudLines(h); Time;
				FOR i := 0 TO h.n - 1 DO Line(h.s[i]) END;
				Sums; Line("--");
				next := next + step
			END
		END;
		WHILE ~T.Idle() DO END;
		IF threads > 0 THEN IF View.StartThreads(0) THEN END END;
		TC.Close; City.Close({}); TC.Transit(FALSE)
	END Probe;

END Gl3d_devTrafficHud.
