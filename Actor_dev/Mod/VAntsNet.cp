MODULE Actor_devVAntsNet;
(** Кластер муравьёв: муравьи — виртуальные акторы ActorVGrain, разнесённые
	по узлам ActorVNet; ход через границу узла — письмо (docs/vactors-plan.md,
	шаг 7; tools/test-vants-net.sh; параметры — внешние переменные).

	Поле — полоса столбцов на узел (узел i держит столбцы [i*w, (i+1)*w),
	w = ceil(side / N)); феромон — массив байт узла, муравей его видит только
	в своей полосе. Муравей — актор вида "vantn", ключ = (номер + 1) * 256 +
	соль: адрес владельца ключа решает ActorVNet по хешу, поэтому «муравей
	живёт в полосе s» значит «его ключ имеет соль, при которой владелец —
	узел s» (Home). Ход, который выводит муравья из полосы, — письмо Arrive с
	состоянием муравья (запись без указателей, 40 байт) ключу Home(номер,
	новая полоса); старая ячейка помечается «ушёл» и больше не считается.
	Каждый ход продолжается письмом Go самому себе, пока не пройдено rounds
	ходов, — драйвера по ходам нет.

	Горячий путь (Handle, Home, Pass) выделений не делает: состояние — ячейка
	вне кучи, письма — записи на стеке, имена узлов — готовый массив. Новых
	интерфейсов ядра модуль не вводит. Порча для теста — параметр MUT:
	mutDrop — Arrive не отправляется (муравей пропал), mutNoGone — ушедший
	остаётся «живым» (муравей удвоился). *)

	IMPORT SYSTEM, Kernel, Dialog, Strings, Services, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VN := ActorVNet, VT := ActorVNetTcp;

	CONST
		maxN = 8; places = 8; deposit = 32; runMax = 20000;
		fCarry = 0; fBorn = 1; fGone = 2;
		mutDrop = 0; mutNoGone = 1;

	TYPE
		Ant = RECORD (VG.State)
			x, y: SHORTINT;
			dir, flags, place, pad: BYTE;
			seed, steps, brought: INTEGER
		END;
		Go = RECORD (ActorV.Msg) round: INTEGER END;
		Arrive = RECORD (ActorV.Msg) x, y, dir, flags, place, seed, steps, brought, round: INTEGER END;
		Get = RECORD (ActorV.Visitor) a: Ant END;

	VAR
		dir, role: ARRAY 256 OF CHAR;
		idx, n, side, width, rounds, ants, mut: INTEGER;
		kind: VG.Kind; sample: Ant; noTemp: VG.NoTemp;
		names: ARRAY maxN OF VN.Name;
		field: POINTER TO ARRAY OF BYTE;
		nest: INTEGER;
		px, py: ARRAY places OF INTEGER;
		dxs, dys: ARRAY 8 OF INTEGER;
		moves, sent, arrived, refused, noHome: LONGINT;
		w: VT.Wire;

	(* --- поле и полосы -------------------------------------------------------------- *)

	PROCEDURE StripOf (x: INTEGER): INTEGER;
	BEGIN
		RETURN x DIV width
	END StripOf;

	PROCEDURE Home (ant, s: INTEGER; OUT id: VG.Id): BOOLEAN;
	(** Адрес муравья ant в полосе s: ключ с солью, чей владелец — узел s. *)
		VAR salt: INTEGER; key: LONGINT; o: VN.Name;
	BEGIN
		FOR salt := 0 TO 255 DO
			key := (LONG(ant) + 1) * 256 + salt;
			VN.OwnerOf(key, o);
			IF o = names[s] THEN VG.IdOf(kind, key, id); RETURN TRUE END
		END;
		RETURN FALSE
	END Home;

	PROCEDURE Clamp (v: INTEGER): INTEGER;
	BEGIN
		IF v < 0 THEN RETURN 0 ELSIF v >= side THEN RETURN side - 1 ELSE RETURN v END
	END Clamp;

	PROCEDURE Sign (d: INTEGER): INTEGER;
	BEGIN
		IF d > 0 THEN RETURN 1 ELSIF d < 0 THEN RETURN -1 ELSE RETURN 0 END
	END Sign;

	PROCEDURE Next (VAR seed: INTEGER): INTEGER;
	BEGIN
		seed := seed * 1103515245 + 12345;
		RETURN seed DIV 65536 MOD 32768
	END Next;

	PROCEDURE Sniff (x, y, r: INTEGER; OUT d: INTEGER);
		VAR i, nx, ny, best, v: INTEGER;
	BEGIN
		d := r MOD 8; best := 0;
		FOR i := 0 TO 7 DO
			nx := x + dxs[i]; ny := y + dys[i];
			IF (nx >= 0) & (nx < side) & (ny >= 0) & (ny < side) THEN
				v := field[ny * side + nx] MOD 256;
				IF v > best THEN best := v; d := i END
			END
		END
	END Sniff;

	PROCEDURE DirOf (dx, dy: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO IF (dxs[i] = dx) & (dys[i] = dy) THEN RETURN i END END;
		RETURN 0
	END DirOf;

	(* --- муравей -------------------------------------------------------------------- *)

	PROCEDURE Born (VAR s: Ant; ant: INTEGER);
		VAR seed, wd: INTEGER;
	BEGIN
		seed := ant * 7919 + 13;
		wd := MIN(width, side - idx * width);
		s.x := SHORT(idx * width + Next(seed) MOD wd); s.y := SHORT(Next(seed) MOD side);
		s.place := SHORT(SHORT(Next(seed) MOD places)); s.dir := SHORT(SHORT(Next(seed) MOD 8));
		s.seed := seed; s.flags := SHORT(SHORT(ORD({fBorn})))
	END Born;

	PROCEDURE Step (VAR s: Ant; IN self: VG.Id; round: INTEGER);
		VAR x, y, tx, ty, dx, dy, d, r, seed, i, s2, ant: INTEGER; fl: SET; a: Arrive; g: Go; to: VG.Id; ok: BOOLEAN;
	BEGIN
		ant := SHORT(self.key DIV 256 - 1);
		IF s.flags = 0 THEN Born(s, ant) END;
		x := s.x; y := s.y; seed := s.seed; fl := BITS(s.flags MOD 256);
		IF fCarry IN fl THEN tx := nest; ty := nest ELSE tx := px[s.place MOD 256]; ty := py[s.place MOD 256] END;
		r := Next(seed);
		IF r MOD 3 = 0 THEN
			IF fCarry IN fl THEN d := Next(seed) MOD 8 ELSE Sniff(x, y, Next(seed), d) END;
			dx := dxs[d]; dy := dys[d]
		ELSE
			dx := Sign(tx - x); dy := Sign(ty - y)
		END;
		x := Clamp(x + dx); y := Clamp(y + dy);
		IF (dx # 0) OR (dy # 0) THEN s.dir := SHORT(SHORT(DirOf(dx, dy))) END;
		s2 := StripOf(x);
		IF s2 = idx THEN	(* феромон — только своей полосы *)
			IF fCarry IN fl THEN
				i := y * side + x; field[i] := SHORT(SHORT(MIN(255, field[i] MOD 256 + deposit)))
			END
		END;
		IF fCarry IN fl THEN
			IF (x = nest) & (y = nest) THEN EXCL(fl, fCarry); INC(s.brought) END
		ELSIF (ABS(x - tx) <= 1) & (ABS(y - ty) <= 1) THEN INCL(fl, fCarry)
		END;
		s.x := SHORT(x); s.y := SHORT(y); s.seed := seed; s.flags := SHORT(SHORT(ORD(fl)));
		INC(s.steps); INC(moves);
		IF s2 # idx THEN	(* через границу: состояние уходит письмом *)
			IF mut = mutDrop THEN
				s.flags := SHORT(SHORT(ORD(BITS(s.flags MOD 256) + {fGone}))); RETURN
			END;
			a.x := x; a.y := y; a.dir := s.dir; a.flags := s.flags MOD 256; a.place := s.place; a.seed := s.seed;
			a.steps := s.steps; a.brought := s.brought; a.round := round + 1;
			IF Home(ant, s2, to) & VG.Tell(to, a) THEN INC(sent) ELSE INC(refused) END;
			IF mut # mutNoGone THEN s.flags := SHORT(SHORT(ORD(BITS(s.flags MOD 256) + {fGone}))) END
		ELSIF round + 1 < rounds THEN
			g.round := round + 1; ok := VG.Tell(self, g); IF ~ok THEN INC(refused) END
		END
	END Step;

	PROCEDURE (VAR s: Ant) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR g: Go; ok: BOOLEAN;
	BEGIN
		WITH m: Go DO
			IF (m.round < rounds) & ~(fGone IN BITS(s.flags MOD 256)) THEN Step(s, self, m.round) END
		| m: Arrive DO
			s.x := SHORT(m.x); s.y := SHORT(m.y); s.dir := SHORT(SHORT(m.dir)); s.flags := SHORT(SHORT(m.flags));
			s.place := SHORT(SHORT(m.place)); s.seed := m.seed; s.steps := m.steps; s.brought := m.brought;
			INC(arrived);
			IF m.round < rounds THEN g.round := m.round; ok := VG.Tell(self, g); IF ~ok THEN INC(refused) END END
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Ant)
	END Do;

	(* --- узел ----------------------------------------------------------------------- *)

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

	PROCEDURE Put (IN name, text: ARRAY OF CHAR);
		VAR p, q: ARRAY 512 OF SHORTCHAR; t: ARRAY 512 OF CHAR; fd, r: INTEGER; s: ARRAY 256 OF SHORTCHAR; k: SYSTEM.ADDRESS;
	BEGIN
		t := name + ".tmp"; Path(t, q); Path(name, p);
		fd := Libc.open(q, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {7, 8});
		IF fd < 0 THEN RETURN END;
		s := SHORT(text$); k := Libc.write(fd, SYSTEM.ADR(s[0]), LEN(s$));
		r := Libc.close(fd); r := Libc.rename(q, p)
	END Put;

	PROCEDURE PutInt (IN name: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Put(name, s)
	END PutInt;

	PROCEDURE Cat (VAR s: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); s := s + d + " "
	END Cat;

	PROCEDURE NodeName (i: INTEGER; OUT s: ARRAY OF CHAR);
		VAR d: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(i, d); s := "N" + d
	END NodeName;

	PROCEDURE Pass (ms: INTEGER);
		VAR k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := VT.Poll(w, ms);
		k := ActorV.Run(runMax);
		ok := VG.Flush(); k := VN.Flush()
	END Pass;

	PROCEDURE Start;
	(* каждому своему муравью (номер mod N = idx) — первый ход; пачками *)
		VAR a, j: INTEGER; g: Go; id: VG.Id; ok: BOOLEAN;
	BEGIN
		g.round := rounds;	(* разогрев: по письму-пустышке каждому другому узлу — соединения открыты до счёта выделений *)
		FOR a := 0 TO n - 1 DO
			IF (a # idx) & Home(ants + idx, a, id) THEN ok := VG.Tell(id, g) END
		END;
		FOR j := 1 TO 30 DO Pass(1) END;
		g.round := 0; a := idx; j := 0;
		WHILE a < ants DO
			IF Home(a, idx, id) THEN ok := VG.Tell(id, g) ELSE INC(noHome) END;
			INC(j); INC(a, n);
			IF j = 5000 THEN j := 0; Pass(0) END
		END
	END Start;

	PROCEDURE Audit;
	(* живые муравьи узла: число, сумма номеров, ходов, донесённого, вне полосы *)
		VAR pos, cnt, outside: INTEGER; key, ids, steps, got: LONGINT; id: VG.Id; g: Get; s: ARRAY 256 OF CHAR;
	BEGIN
		cnt := 0; outside := 0; ids := 0; steps := 0; got := 0; pos := 0;
		WHILE VG.NextActive(kind, pos, key) DO
			VG.IdOf(kind, key, id);
			IF VG.With(id, g) & (g.a.flags # 0) & ~(fGone IN BITS(g.a.flags MOD 256)) THEN
				INC(cnt); INC(ids, key DIV 256 - 1); INC(steps, g.a.steps); INC(got, g.a.brought);
				IF StripOf(g.a.x) # idx THEN INC(outside) END
			END
		END;
		s := ""; Cat(s, cnt); Cat(s, ids); Cat(s, steps); Cat(s, got); Cat(s, outside);
		Put(role + ".audit", s)
	END Audit;

	PROCEDURE Run*;
		VAR res, i, c: INTEGER; nm: VN.Name; d: ARRAY 12 OF CHAR; adr, host, s: ARRAY 64 OF CHAR; ch, started, aud: BOOLEAN;
			t0, tStart, tLast, tWrite, lastMoves, wrMoves, allocs, a0, passes: LONGINT; gm: Go; am: Arrive;
	BEGIN
		GetPar("DIR", dir); GetPar("ROLE", role); GetPar("HOST", host); IF host = "" THEN host := "127.0.0.1" END;
		idx := GetInt("IDX", 0); n := GetInt("N", 1); ASSERT((n >= 1) & (n <= maxN), 20);
		i := GetInt("BASE", 7500); side := GetInt("SIDE", 512); rounds := GetInt("ROUNDS", 100);
		ants := GetInt("ANTS", 10000); mut := GetInt("MUT", -1);
		width := (side + n - 1) DIV n; nest := side DIV 2;
		c := side DIV 4;
		px[0] := nest - c; py[0] := nest - c; px[1] := nest + c; py[1] := nest - c;
		px[2] := nest - c; py[2] := nest + c; px[3] := nest + c; py[3] := nest + c;
		px[4] := nest; py[4] := nest - c; px[5] := nest; py[5] := nest + c;
		px[6] := nest - c; py[6] := nest; px[7] := nest + c; py[7] := nest;
		NEW(field, side * side);
		VG.RegisterKind("vantn", sample, noTemp, NIL, kind, res); ASSERT(res = VG.ok, 100);
		VN.Declare(gm, res); ASSERT(res = ActorV.ok, 102);
		VN.Declare(am, res); ASSERT(res = ActorV.ok, 103);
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
		Put(role + ".ready", "1");
		started := FALSE; aud := FALSE; tStart := 0; tLast := 0; tWrite := 0; lastMoves := 0; wrMoves := -1;
		allocs := 0; passes := 0; t0 := Services.Ticks();
		WHILE ~Exists("stop") & (Services.Ticks() - t0 < 600000) DO
			a0 := Kernel.AllocCount();
			IF ActorV.Ready() > 0 THEN Pass(0) ELSE Pass(1) END;
			INC(allocs, Kernel.AllocCount() - a0); INC(passes);
			IF moves # lastMoves THEN lastMoves := moves; tLast := Services.Ticks() END;
			IF ~started & Exists("go") THEN
				started := TRUE; tStart := Services.Ticks(); tLast := tStart;
				Start
			END;
			IF (moves # wrMoves) & (Services.Ticks() - tWrite >= 200) THEN
				wrMoves := moves; tWrite := Services.Ticks(); PutInt(role + ".moves", moves)
			END;
			IF ~aud & Exists("audit") THEN
				aud := TRUE; PutInt(role + ".moves", moves); Audit;
				s := ""; Cat(s, moves); Cat(s, sent); Cat(s, arrived); Cat(s, refused); Cat(s, noHome);
				Cat(s, allocs); Cat(s, tLast - tStart); Cat(s, passes);
				Put(role + ".stat", s)
			END
		END;
		VT.Shutdown(w);
		Put(role + ".done", "1")
	END Run;

BEGIN
	dxs[0] := 1; dys[0] := 0; dxs[1] := 1; dys[1] := 1; dxs[2] := 0; dys[2] := 1; dxs[3] := -1; dys[3] := 1;
	dxs[4] := -1; dys[4] := 0; dxs[5] := -1; dys[5] := -1; dxs[6] := 0; dys[6] := -1; dxs[7] := 1; dys[7] := -1
END Actor_devVAntsNet.
