MODULE Obx_devLifeNet;
(** Particle Life на кластере ActorVNet: клетки ObxLife на 1–8 узлах, ореол между полосами идёт письмами
	по сети (tools/test-life-net.sh; параметры — внешние переменные командной строки; ADR 0064).

	Поле режется на полосы столбцов клеток: клетка (cx, cy) живёт на узле cx * N DIV G. Адрес клетки —
	ключ ActorVGrain, владельца ключа решает ActorVNet (рандеву-хеш), поэтому «клетка живёт на узле s» значит
	«ключ клетки имеет соль, при которой владелец — узел s» (ObxLife.Place, соль 0..255, подбор через
	VN.OwnerOf, как Home у муравьёв). Письма соседей между полосами — Exch по сети, внутри полосы — в память.
	Каждый узел сам посылает Go только своим клеткам; клетки рождаются по первому письму.

	Ход прогона — по файлам в общем каталоге: go — узлы шлют Go (разогрев WARM шагов, в это время открываются
	соединения и растут таблицы); узел пишет ROLE.p1, когда его клетки на шаге WARM и приняли все письма
	(ObxLife.Quiet); go2 — ещё STEPS шагов, замер; ROLE.p2 — время, выделения на проходах, счётчики; audit —
	сверка клеток узла: ROLE.audit. Новых интерфейсов ядра модуль не вводит. Порчи для теста: LMUT — номер
	порчи ObxLife.mutations (0 — перешедшая частица не отправляется, 1 — ореол не отправляется), NMUT — номер
	порчи ActorVNet.mutations (8 — в заголовке кадра на запись меньше: последнее письмо каждого кадра
	теряется по пути между узлами). *)

	IMPORT SYSTEM, Kernel, Dialog, Strings, Services, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VN := ActorVNet, VT := ActorVNetTcp, Life := ObxLife;

	CONST
		maxN = 8; runMax = 20000; maxName = 12;

	TYPE
		Names = ARRAY maxN OF VN.Name;

	VAR
		dir, role: ARRAY 256 OF CHAR;
		idx, n, g, steps, warm: INTEGER;
		names: Names;
		mine: POINTER TO ARRAY OF BOOLEAN;
		own: INTEGER;	(* клеток на этом узле *)
		w: VT.Wire;

	(* --- файлы ---------------------------------------------------------------------- *)

	PROCEDURE GetPar (IN key: ARRAY OF CHAR; OUT val: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, val, res); IF res # 0 THEN val := "" END
	END GetPar;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		GetPar(key, s); IF s = "" THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Path (IN name: ARRAY OF CHAR; OUT p: ARRAY OF SHORTCHAR);
		VAR s: ARRAY 512 OF CHAR;
	BEGIN
		s := dir + "/" + name; p := SHORT(s$)
	END Path;

	PROCEDURE Exists (IN name: ARRAY OF CHAR): BOOLEAN;
		VAR p: ARRAY 512 OF SHORTCHAR; fd, r: INTEGER;
	BEGIN
		Path(name, p); fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN RETURN FALSE END;
		r := Libc.close(fd); RETURN TRUE
	END Exists;

	PROCEDURE PutRaw (IN name: ARRAY OF CHAR; IN b: ARRAY OF SHORTCHAR; len: INTEGER);
		VAR p, q: ARRAY 512 OF SHORTCHAR; t: ARRAY 512 OF CHAR; fd, r, put: INTEGER; k: SYSTEM.ADDRESS;
	BEGIN
		t := name + ".tmp"; Path(t, q); Path(name, p);
		fd := Libc.open(q, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {7, 8});
		IF fd < 0 THEN RETURN END;
		put := 0;
		WHILE put < len DO
			k := Libc.write(fd, SYSTEM.ADR(b[put]), len - put);
			IF SYSTEM.VAL(INTEGER, k) <= 0 THEN put := len ELSE INC(put, SYSTEM.VAL(INTEGER, k)) END
		END;
		r := Libc.close(fd); r := Libc.rename(q, p)
	END PutRaw;

	PROCEDURE Put (IN name, text: ARRAY OF CHAR);
		VAR s: ARRAY 512 OF SHORTCHAR;
	BEGIN
		s := SHORT(text$); PutRaw(name, s, LEN(s$))
	END Put;

	PROCEDURE Cat (VAR s: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); s := s + d + " "
	END Cat;

	PROCEDURE NodeName (i: INTEGER; OUT s: ARRAY OF CHAR);
		VAR d: ARRAY maxName OF CHAR;
	BEGIN
		Strings.IntToString(i, d); s := "N" + d
	END NodeName;

	(* --- проход и размещение клеток ----------------------------------------------------- *)

	PROCEDURE Pass (ms: INTEGER);
		VAR k: INTEGER;
	BEGIN
		k := VT.Poll(w, ms);
		k := ActorV.Run(runMax);
		k := VN.Flush()	(* письма на провод — в конце прохода одним кадром на узел *)
	END Pass;

	PROCEDURE PlaceAll;
	(* Каждой клетке — соль, при которой владелец её ключа — узел её полосы *)
		VAR c, target, s: INTEGER; id: VG.Id; o: VN.Name;
	BEGIN
		own := 0; NEW(mine, g * g);
		FOR c := 0 TO g * g - 1 DO
			target := (c MOD g) * n DIV g;
			s := 0; Life.CellId(c, s, id); VN.OwnerOf(id.key, o);
			WHILE o # names[target] DO
				INC(s); ASSERT(s < 256, 30); Life.CellId(c, s, id); VN.OwnerOf(id.key, o)
			END;
			Life.Place(c, s);
			mine[c] := target = idx; IF mine[c] THEN INC(own) END
		END
	END PlaceAll;

	PROCEDURE Order (limit: INTEGER);
	(* своим клеткам — считать шаги до limit *)
		VAR c: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR c := 0 TO g * g - 1 DO IF mine[c] THEN ok := Life.Order(c, limit) END END
	END Order;

	PROCEDURE Audit;
		VAR total, h1, h2: LONGINT; by: ARRAY 8 OF LONGINT; out, lo, hi: INTEGER; s: ARRAY 256 OF CHAR;
	BEGIN
		Life.Audit(total, by, h1, h2, out, lo, hi);
		s := ""; Cat(s, total); Cat(s, h1); Cat(s, h2); Cat(s, out); Cat(s, lo); Cat(s, hi); Cat(s, Life.kind.active);
		Put(role + ".audit", s)
	END Audit;

	(* --- узел ----------------------------------------------------------------------- *)

	PROCEDURE Run*;
		VAR res, i, c, phase: INTEGER; nm: VN.Name; d: ARRAY maxName OF CHAR; adr, host: ARRAY 64 OF CHAR; s: ARRAY 512 OF CHAR;
			ch: BOOLEAN; t0, tGo, tChk, allocs, a0, passes, steps0: LONGINT; gm: Life.Go; em: Life.Exch;
			k, species, per, seed, lm, nmut: INTEGER;
	BEGIN
		GetPar("DIR", dir); GetPar("ROLE", role); GetPar("HOST", host); IF host = "" THEN host := "127.0.0.1" END;
		idx := GetInt("IDX", 0); n := GetInt("N", 1); ASSERT((n >= 1) & (n <= maxN), 20);
		i := GetInt("BASE", 7600); g := GetInt("G", 6); species := GetInt("K", 4); per := GetInt("PER", 24);
		seed := GetInt("SEED", 7); warm := GetInt("WARM", 100); steps := GetInt("STEPS", 100);
		lm := GetInt("LMUT", -1); nmut := GetInt("NMUT", -1);
		Life.Init(g, species, per, seed, res); ASSERT(res = VG.ok, 100);
		IF lm >= 0 THEN Life.mutations := {lm} END;
		IF nmut >= 0 THEN VN.mutations := {nmut} END;
		VN.Declare(gm, res); ASSERT(res = ActorV.ok, 102);
		VN.Declare(em, res); ASSERT(res = ActorV.ok, 103);
		FOR c := 0 TO n - 1 DO NodeName(c, names[c]) END;
		Strings.IntToString(i + idx, d); adr := host + ":" + d;
		VT.New(adr, w, res); ASSERT(res = 0, 101);
		VN.Join(names[idx], w);
		FOR c := 0 TO n - 1 DO
			IF c # idx THEN
				Strings.IntToString(i + c, d); adr := host + ":" + d;
				VT.Peer(w, names[c], adr); ch := VN.SetAlive(names[c], TRUE)
			END
		END;
		res := VN.Rebalance();
		PlaceAll;
		Put(role + ".ready", "1");
		phase := 0; allocs := 0; passes := 0; tChk := 0; tGo := 0; a0 := 0; steps0 := 0;
		t0 := Services.Ticks();
		WHILE ~Exists("stop") & (Services.Ticks() - t0 < 600000) DO
			IF (phase = 3) & (ActorV.Ready() > 0) THEN
				a0 := Kernel.AllocCount(); Pass(0); INC(allocs, Kernel.AllocCount() - a0)
			ELSIF phase = 3 THEN
				a0 := Kernel.AllocCount(); Pass(1); INC(allocs, Kernel.AllocCount() - a0)
			ELSIF ActorV.Ready() > 0 THEN Pass(0)
			ELSE Pass(1)
			END;
			INC(passes);
			IF Services.Ticks() - tChk >= 10 THEN
				tChk := Services.Ticks();
				IF phase = 0 THEN
					IF Exists("go") THEN Order(warm); phase := 1 END
				ELSIF phase = 1 THEN
					IF (Life.Quiet(warm) = own) THEN Put(role + ".p1", "1"); phase := 2 END
				ELSIF phase = 2 THEN
					IF Exists("go2") THEN
						allocs := 0; steps0 := Life.cellSteps; tGo := Services.Ticks(); Order(warm + steps); phase := 3
					END
				ELSIF phase = 3 THEN
					IF Life.Quiet(warm + steps) = own THEN
						s := ""; Cat(s, Services.Ticks() - tGo); Cat(s, allocs); Cat(s, Life.cellSteps - steps0);
						Cat(s, Life.refused); Cat(s, VN.sent); Cat(s, VN.received); Cat(s, VN.framesOut);
						Cat(s, VN.bytesOut); Cat(s, VN.dropped); Cat(s, VN.badLayout); Cat(s, Life.sent); Cat(s, own);
						Put(role + ".p2", s); phase := 4
					END
				ELSIF phase = 4 THEN
					IF Exists("audit") THEN Audit; phase := 5 END
				END
			END
		END;
		VT.Shutdown(w);
		Put(role + ".done", "1")
	END Run;

END Obx_devLifeNet.
