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
	остаётся «живым» (муравей удвоился).

	Потеря узла (FAIL=1, docs/measurements.md §37, ADR 0062). Поле — ZONES
	зон (по ZK на узел при полном составе), зона — КОРЗИНА ключей ActorVNet:
	все муравьи зоны живут по ключам одной корзины, владелец корзины —
	владелец зоны, и она переезжает целиком, когда состав меняется. Ключ
	муравья номер a в зоне z подбирается обращением хеша корзины (HomeZ), а
	не перебором соли, и от состава кластера не зависит. Муравей — журнальный
	вид: хранилище снимков и журнал узла в общем каталоге, снимок после
	каждого прохода Pass (VG.SetSnapEvery(kind, 1), порядок «журнал и снимки
	— потом письма на провод»). Ушедшая ячейка (fGone) хранит полное
	состояние муравья и повторно шлёт Arrive (Resume); принимающая ячейка
	отбрасывает Arrive, если steps не больше своего, а Go — если round не
	равен steps: письма «хотя бы раз» безвредны. Узел убивают (kill -9);
	выжившие приостанавливаются (paused: письма принимаются, ход не идёт),
	первый из них (усыновитель) открывает снимки погибшего слоем хранилища
	(Layered), считает состав без него и Rebalance переносит чужие ключи
	снимками, свои он перезаписывает себе (TakeOut и PutIn); остальные
	считают состав, когда снимки дошли; после всех — Resume поднятым ячейкам
	и ушедшим ячейкам выживших, чей адресат жил на погибшем. Порча для
	теста: mutNoAdopt — снимки погибшего не поднимаются, mutNoFence — Arrive
	и Go не проверяются. *)

	IMPORT SYSTEM, Kernel, Dialog, Strings, Services, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VN := ActorVNet, VT := ActorVNetTcp, VJ := ActorVJournal, ActorVHash;

	CONST
		maxN = 8; places = 8; deposit = 32; runMax = 20000; runCap = 4000;
		maxZ = 64; tabR = 12; buckets = VN.buckets;
		fCarry = 0; fBorn = 1; fGone = 2;
		mutDrop = 0; mutNoGone = 1; mutNoAdopt = 2; mutNoFence = 3; mutNoDetect = 4; mutNoStop = 5;
		opPulse = 0; opVerdict = 1;
		extBase = 40000000H; antHi = 4294967296; kindName = "vantn"; typeName = "Actor_devVAntsNet.Ant";
		(* состояние восстановления *)
		rcIdle = 0; rcWaitShip = 1; rcWaitUpd = 2; rcDone = 3;

	TYPE
		Ant = RECORD (VG.State)
			x, y: SHORTINT;
			dir, flags, place, zone: BYTE;
			seed, steps, brought: INTEGER
		END;
		Go = RECORD (ActorV.Msg) round: INTEGER END;
		Resume = RECORD (ActorV.Msg) tag: INTEGER END;
		Pulse = RECORD (ActorV.Msg) from, op, dead: INTEGER END;	(* сердцебиение узла и приговор решающего *)
		Arrive = RECORD (ActorV.Msg) x, y, dir, flags, place, seed, steps, brought, round: INTEGER END;
		Get = RECORD (ActorV.Visitor) a: Ant END;

		Keys = POINTER TO ARRAY OF LONGINT;

		(** Хранилище из двух слоёв: свой файл снимков и (после потери узла)
			файл погибшего, открытый только для чтения снимков и удаления.
			Запись — в свой слой; чтение — сначала свой, потом чужой. *)
		Layered = POINTER TO RECORD (VG.Store) own, ext: VG.Store END;

	VAR
		dir, role: ARRAY 256 OF CHAR;
		idx, n, side, width, rounds, ants, mut: INTEGER;
		fail: BOOLEAN;
		zones, zk, zwidth: INTEGER;
		kind: VG.Kind; sample: Ant; noTemp: VG.NoTemp;
		names: ARRAY maxN OF VN.Name;
		field: POINTER TO ARRAY OF BYTE;
		nest: INTEGER;
		px, py: ARRAY places OF INTEGER;
		dxs, dys: ARRAY 8 OF INTEGER;
		moves, sent, arrived, refused, noHome: LONGINT;
		stale, fenced, resent, rehomed, kicked: LONGINT;
		w: VT.Wire;
		(* зоны — группы корзин *)
		zkey: ARRAY maxZ OF LONGINT;	(* ключ одной из корзин зоны: владелец зоны *)
		zstart, zcount: ARRAY maxZ OF INTEGER;
		zbk: POINTER TO ARRAY OF INTEGER;	(* корзины зон подряд: зона z — zbk[zstart[z] .. zstart[z] + zcount[z] - 1] *)
		local, wasDead: ARRAY maxZ OF BOOLEAN;
		zoneOfB: POINTER TO ARRAY OF BYTE;
		bkey: POINTER TO ARRAY OF LONGINT;	(* корзина -> наименьший ключ в ней *)
		tab: POINTER TO ARRAY OF INTEGER;	(* корзина -> tabR значений обращения хеша *)
		tabN: POINTER TO ARRAY OF INTEGER;
		kk: INTEGER;
		(* хранилище и восстановление *)
		ownSt, extSt: VJ.FileStore; logF: VJ.FileLog; lay: Layered; kno: INTEGER;
		paused: BOOLEAN; rc, deadIdx, adopter: INTEGER; tNotice, recMs: LONGINT;
		kickKeys, pend: Keys; npend: INTEGER; why: INTEGER;
		tPoll, tRun, tFlush: LONGINT;
		(* обнаружение отказа (DETECT > 0, FAIL=1): сердцебиение письмами, приговор решающего, вынос *)
		detectMs, pulseMs: INTEGER; heard: ARRAY maxN OF LONGINT; down: ARRAY maxN OF BOOLEAN;
		pid: ARRAY maxN OF VG.Id; lastBeat, prevTop: LONGINT; vDead, vFrom: INTEGER;
		selfFenced: BOOLEAN; fenceName: ARRAY 32 OF CHAR; pulsesIn, gapMs: LONGINT;
		cntFd: INTEGER;	(* ROLE.cnt: ходы узла, 8 байт на месте, обновляются каждый проход (читает тест) *)

	(* --- хранилище из двух слоёв ------------------------------------------------------ *)

	PROCEDURE (s: Layered) TypeNo* (IN name: ARRAY OF CHAR): INTEGER;
	BEGIN
		RETURN s.own.TypeNo(name)
	END TypeNo;

	PROCEDURE (s: Layered) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		RETURN s.own.Put(kind, key, b, len)
	END Put;

	PROCEDURE (s: Layered) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
	BEGIN
		IF s.own.Get(kind, key, b, len) THEN RETURN TRUE END;
		RETURN (s.ext # NIL) & s.ext.Get(kind, key, b, len)
	END Get;

	PROCEDURE (s: Layered) Delete* (kind: INTEGER; key: LONGINT);
	BEGIN
		s.own.Delete(kind, key);
		IF s.ext # NIL THEN s.ext.Delete(kind, key) END
	END Delete;

	PROCEDURE (s: Layered) Next* (kind: INTEGER; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
		VAR p: INTEGER; r: BOOLEAN;
	BEGIN
		key := 0;
		IF pos < extBase THEN
			IF s.own.Next(kind, pos, key) THEN RETURN TRUE END;
			pos := extBase
		END;
		IF s.ext = NIL THEN RETURN FALSE END;
		p := pos - extBase; r := s.ext.Next(kind, p, key); pos := extBase + p;
		RETURN r
	END Next;

	PROCEDURE (s: Layered) Sync* (): BOOLEAN;
	BEGIN
		RETURN s.own.Sync()
	END Sync;

	PROCEDURE (s: Layered) Compact* (): BOOLEAN;
	BEGIN
		RETURN s.own.Compact()
	END Compact;

	(* --- поле и зоны ------------------------------------------------------------------ *)

	PROCEDURE ZoneOf (x: INTEGER): INTEGER;
	BEGIN
		RETURN MIN(x DIV zwidth, zones - 1)
	END ZoneOf;

	PROCEDURE CellZone (key: LONGINT): INTEGER;
	(* зона ячейки по её ключу *)
		VAR z: INTEGER;
	BEGIN
		IF ~fail THEN RETURN idx END;
		z := zoneOfB[VN.Bucket(key)] MOD 256;
		IF z = 255 THEN RETURN 0 END;
		RETURN z
	END CellZone;

	PROCEDURE AntOf (key: LONGINT): INTEGER;
	BEGIN
		IF fail THEN RETURN SHORT(key DIV antHi - 1) ELSE RETURN SHORT(key DIV 256 - 1) END
	END AntOf;

	PROCEDURE HomeZ (ant, z: INTEGER; OUT id: VG.Id): BOOLEAN;
	(** Ключ муравья ant в зоне z — в одной из корзин зоны (по номеру муравья): ключ =
		g * 2^32 + l1 * 2^16 + l0, g = ant + 1. Хеш корзины зависит от g * 65599^2 + l1 * 65599 + l0
		по модулю 2^32; l1 и l0 берутся по готовой таблице «корзина -> значение при g = 0» (tab), а
		проверка — сам VN.Bucket. Перебор соли не нужен, ключ от состава кластера не зависит. *)
		VAR g, j, t, b: INTEGER; tl, l1, l0, key: LONGINT;
	BEGIN
		g := ant + 1; b := zbk[zstart[z] + ant MOD zcount[z]];
		FOR j := 0 TO tabN[b] - 1 DO
			t := tab[b * tabR + j] - g * kk;
			tl := t; IF tl < 0 THEN tl := tl + antHi END;
			l1 := tl DIV 65599; l0 := tl - l1 * 65599;
			IF (l1 < 65536) & (l0 < 65536) THEN
				key := g * antHi + l1 * 65536 + l0;
				IF VN.Bucket(key) = b THEN VG.IdOf(kind, key, id); RETURN TRUE END
			END
		END;
		RETURN FALSE
	END HomeZ;

	PROCEDURE Home (ant, s: INTEGER; OUT id: VG.Id): BOOLEAN;
	(** Адрес муравья ant в зоне s. Без FAIL: ключ с солью, чей владелец — узел s. *)
		VAR salt: INTEGER; key: LONGINT; o: VN.Name;
	BEGIN
		IF fail THEN RETURN HomeZ(ant, s, id) END;
		FOR salt := 0 TO 255 DO
			key := (LONG(ant) + 1) * 256 + salt;
			VN.OwnerOf(key, o);
			IF o = names[s] THEN VG.IdOf(kind, key, id); RETURN TRUE END
		END;
		RETURN FALSE
	END Home;

	PROCEDURE UpdateLocal;
		VAR z: INTEGER;
	BEGIN
		IF fail THEN FOR z := 0 TO zones - 1 DO local[z] := VN.Here(zkey[z]) END
		ELSE FOR z := 0 TO zones - 1 DO local[z] := (z = idx) END
		END
	END UpdateLocal;

	PROCEDURE IntStr (x: INTEGER; OUT s: ARRAY OF CHAR);
		VAR d: ARRAY 12 OF CHAR; i, j: INTEGER;
	BEGIN
		i := 0; REPEAT d[i] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(i) UNTIL x = 0;
		j := 0; WHILE i > 0 DO DEC(i); s[j] := d[i]; INC(j) END; s[j] := 0X
	END IntStr;

	PROCEDURE Rank (b: INTEGER; OUT first, second: INTEGER);
	(* Первый и второй по весу узлы корзины b при полном составе — тем же рандеву-хешем, что у ActorVNet:
	   первый владеет корзиной, второй получит её, когда первый погибнет. *)
		VAR i: INTEGER; ws: ARRAY maxN OF LONGINT; key: ARRAY 12 OF CHAR;
	BEGIN
		IntStr(b, key);
		FOR i := 0 TO n - 1 DO ws[i] := ActorVHash.Weight(names[i], "vgrain", key) END;
		first := 0;
		FOR i := 1 TO n - 1 DO IF (ws[i] > ws[first]) OR (ws[i] = ws[first]) & (names[i] < names[first]) THEN first := i END END;
		second := -1;
		FOR i := 0 TO n - 1 DO
			IF i # first THEN
				IF (second < 0) OR (ws[i] > ws[second]) OR (ws[i] = ws[second]) & (names[i] < names[second]) THEN second := i END
			END
		END
	END Rank;

	PROCEDURE BuildZones;
	(* Корзины 0..buckets-1 делятся на зоны. Узел X при полном составе держит корзины, чей первый по весу
	   — X; они делятся по второму по весу Y: когда X погибнет, корзины класса Y достанутся Y целиком.
	   Каждый класс режется на зоны подряд (zk зон на узел, поровну по классам): зона — корзины одного
	   узла-владельца и одного узла-наследника; зоны одного узла идут подряд по полю (ZoneOf).
	   Таблица обращения хеша — tab: tabR значений l1 * 65599 + l0 при g = 0 на корзину. *)
		VAR x: LONGINT; b, z, X, Y, c, i, p, lo, hi, m, tot, left, nz, l0, l1, fst, snd, need: INTEGER; o: VN.Name;
			cls: ARRAY maxN OF INTEGER; zc: ARRAY maxN OF INTEGER; fr, sc: POINTER TO ARRAY OF BYTE;
	BEGIN
		NEW(bkey, buckets); NEW(zoneOfB, buckets); NEW(zbk, buckets); NEW(fr, buckets); NEW(sc, buckets);
		NEW(tab, buckets * tabR); NEW(tabN, buckets);
		FOR b := 0 TO buckets - 1 DO bkey[b] := -1; zoneOfB[b] := SHORT(SHORT(-1)); tabN[b] := 0 END;
		x := 0; need := 0;
		WHILE need < buckets DO
			b := VN.Bucket(x); IF bkey[b] < 0 THEN bkey[b] := x; INC(need) END; INC(x)
		END;
		FOR b := 0 TO buckets - 1 DO
			Rank(b, fst, snd); fr[b] := SHORT(SHORT(fst)); sc[b] := SHORT(SHORT(snd));
			VN.OwnerOf(bkey[b], o); ASSERT(o = names[fst], 112)
		END;
		z := 0; p := 0;
		FOR X := 0 TO n - 1 DO
			(* классы по второму узлу *)
			m := 0; tot := 0;
			FOR Y := 0 TO n - 1 DO
				IF (Y # X) OR (n = 1) THEN
					c := 0; FOR b := 0 TO buckets - 1 DO IF (fr[b] = X) & ((sc[b] = Y) OR (n = 1)) THEN INC(c) END END;
					cls[m] := Y; zc[m] := c; INC(m); INC(tot, c)
				END
			END;
			left := zk;
			FOR i := 0 TO m - 1 DO
				nz := MAX(1, (zk * zc[i] + tot DIV 2) DIV tot); IF i = m - 1 THEN nz := MAX(1, left) END;
				IF nz > left - (m - 1 - i) THEN nz := left - (m - 1 - i) END;
				DEC(left, nz);
				(* корзины класса — подряд, нарезка на nz зон *)
				lo := p;
				FOR b := 0 TO buckets - 1 DO
					IF (fr[b] = X) & ((sc[b] = cls[i]) OR (n = 1)) THEN zbk[p] := b; INC(p) END
				END;
				hi := p;
				FOR c := 0 TO nz - 1 DO
					zstart[z] := lo + (hi - lo) * c DIV nz; zcount[z] := lo + (hi - lo) * (c + 1) DIV nz - zstart[z];
					ASSERT(zcount[z] > 0, 113);
					zkey[z] := bkey[zbk[zstart[z]]];
					FOR b := zstart[z] TO zstart[z] + zcount[z] - 1 DO zoneOfB[zbk[b]] := SHORT(SHORT(z)) END;
					INC(z)
				END
			END
		END;
		ASSERT((z = zones) & (p = buckets), 114);
		kk := 65599; kk := kk * kk;
		x := 0; need := buckets * tabR;
		WHILE (need > 0) & (x < antHi) DO
			b := VN.Bucket(x);
			IF tabN[b] < tabR THEN
				l1 := SHORT(x DIV 65536); l0 := SHORT(x MOD 65536);
				tab[b * tabR + tabN[b]] := l1 * 65599 + l0; INC(tabN[b]); DEC(need)
			END;
			INC(x)
		END;
		ASSERT(need = 0, 111)
	END BuildZones;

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

	PROCEDURE Born (VAR s: Ant; ant, z: INTEGER);
		VAR seed, lo, wd: INTEGER;
	BEGIN
		seed := ant * 7919 + 13;
		lo := z * zwidth;
		IF z = zones - 1 THEN wd := side - lo ELSE wd := zwidth END;
		s.x := SHORT(lo + Next(seed) MOD wd); s.y := SHORT(Next(seed) MOD side);
		s.place := SHORT(SHORT(Next(seed) MOD places)); s.dir := SHORT(SHORT(Next(seed) MOD 8));
		s.seed := seed; s.zone := SHORT(SHORT(z)); s.flags := SHORT(SHORT(ORD({fBorn})))
	END Born;

	PROCEDURE ToArrive (IN s: Ant; OUT a: Arrive);
	BEGIN
		a.x := s.x; a.y := s.y; a.dir := s.dir; a.flags := s.flags MOD 256 - ORD(BITS(s.flags MOD 256) * {fGone});
		a.place := s.place; a.seed := s.seed; a.steps := s.steps; a.brought := s.brought; a.round := s.steps
	END ToArrive;

	PROCEDURE Step (VAR s: Ant; IN self: VG.Id; round: INTEGER);
		VAR x, y, tx, ty, dx, dy, d, r, seed, i, s2, ant, cz: INTEGER; fl: SET; a: Arrive; g: Go; to: VG.Id; ok: BOOLEAN;
	BEGIN
		ant := AntOf(self.key);
		IF s.flags = 0 THEN Born(s, ant, CellZone(self.key)) END;
		cz := s.zone MOD 256;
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
		s2 := ZoneOf(x);
		IF s2 = cz THEN	(* феромон — только своей зоны *)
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
		IF s2 # cz THEN	(* через границу зоны: состояние уходит письмом *)
			IF mut = mutDrop THEN
				s.flags := SHORT(SHORT(ORD(BITS(s.flags MOD 256) + {fGone}))); RETURN
			END;
			ToArrive(s, a);
			IF ~Home(ant, s2, to) THEN INC(noHome) ELSIF VG.Tell(to, a) THEN INC(sent) ELSE INC(refused); why := VG.lastRes * 100 + ActorV.lastRes END;
			IF mut # mutNoGone THEN s.flags := SHORT(SHORT(ORD(BITS(s.flags MOD 256) + {fGone}))) END
		ELSIF round + 1 < rounds THEN
			g.round := round + 1; ok := VG.Tell(self, g); IF ~ok THEN INC(refused) END
		END
	END Step;

	PROCEDURE (VAR s: Ant) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR g: Go; ok: BOOLEAN; a: Arrive; to: VG.Id;
	BEGIN
		WITH m: Go DO
			IF (m.round < rounds) & ~(fGone IN BITS(s.flags MOD 256)) THEN
				IF (m.round = s.steps) OR (mut = mutNoFence) THEN Step(s, self, m.round) ELSE INC(fenced) END
			END
		| m: Arrive DO
			IF (m.steps > s.steps) OR (mut = mutNoFence) THEN
				s.x := SHORT(m.x); s.y := SHORT(m.y); s.dir := SHORT(SHORT(m.dir)); s.flags := SHORT(SHORT(m.flags));
				s.place := SHORT(SHORT(m.place)); s.seed := m.seed; s.steps := m.steps; s.brought := m.brought;
				s.zone := SHORT(SHORT(CellZone(self.key)));
				INC(arrived);
				IF m.steps < rounds THEN g.round := m.steps; ok := VG.Tell(self, g); IF ~ok THEN INC(refused) END END
			ELSE INC(stale)
			END
		| m: Pulse DO
			IF (m.from >= 0) & (m.from < n) THEN heard[m.from] := Services.Ticks(); INC(pulsesIn) END;
			IF m.op = opVerdict THEN vFrom := m.from; vDead := m.dead END
		| m: Resume DO
			IF s.flags = 0 THEN
			ELSIF fGone IN BITS(s.flags MOD 256) THEN
				ToArrive(s, a);
				IF Home(AntOf(self.key), ZoneOf(s.x), to) & VG.Tell(to, a) THEN INC(resent) ELSE INC(refused) END
			ELSIF s.steps < rounds THEN
				g.round := s.steps; ok := VG.Tell(self, g); IF ~ok THEN INC(refused) END
			END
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
		VAR s: ARRAY 256 OF SHORTCHAR;
	BEGIN
		s := SHORT(text$); PutRaw(name, s, LEN(s$))
	END Put;

	PROCEDURE PutInt (IN name: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Put(name, s)
	END PutInt;

	PROCEDURE ReadInt (IN name: ARRAY OF CHAR; OUT x: LONGINT): BOOLEAN;
		VAR p: ARRAY 512 OF SHORTCHAR; fd, r, i, k: INTEGER; b: ARRAY 40 OF SHORTCHAR; got: SYSTEM.ADDRESS;
	BEGIN
		x := 0; Path(name, p); fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN RETURN FALSE END;
		got := Libc.read(fd, SYSTEM.ADR(b[0]), 39); r := Libc.close(fd);
		k := SYSTEM.VAL(INTEGER, got); IF k <= 0 THEN RETURN FALSE END;
		i := 0; WHILE (i < k) & (b[i] >= "0") & (b[i] <= "9") DO x := x * 10 + ORD(b[i]) - ORD("0"); INC(i) END;
		RETURN i > 0
	END ReadInt;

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

	PROCEDURE WriteCnt;
		VAR k: SYSTEM.ADDRESS;
	BEGIN
		IF Libc.lseek64(cntFd, 0, Libc.SEEK_SET) = 0 THEN k := Libc.write(cntFd, SYSTEM.ADR(moves), 8) END
	END WriteCnt;

	PROCEDURE Fenced (): BOOLEAN;
	(* Вынос: решающий пишет файл fence<узел> до приговора. Узел, нашедший его, исключён: ходов и писем
	   больше не делает (остановился бы и без файла по провалу в часах, но файл — токен хранилища:
	   приходит и к узлу, которого остальные считают мёртвым, а он жив). *)
	BEGIN
		IF (detectMs > 0) & ~selfFenced & (mut # mutNoStop) & Exists(fenceName) THEN selfFenced := TRUE END;
		RETURN selfFenced
	END Fenced;

	PROCEDURE Pass (ms: INTEGER);
		VAR k, cap: INTEGER; ok: BOOLEAN; t0, t1: LONGINT;
	BEGIN
		IF Fenced() THEN RETURN END;	(* исключённый узел ничего не разбирает и не шлёт *)
		t0 := Services.Ticks();
		k := VT.Poll(w, ms);
		IF paused THEN RETURN END;	(* восстановление: письма принимаются, ход не идёт *)
		IF fail THEN cap := runCap ELSE cap := runMax END;
		t1 := Services.Ticks(); INC(tPoll, t1 - t0);
		k := ActorV.Run(cap);
		IF cntFd >= 0 THEN WriteCnt END;	(* счёт — до снимков: он не меньше ходов, попавших в снимки *)
		t0 := Services.Ticks(); INC(tRun, t0 - t1);
		IF Fenced() THEN RETURN END;	(* проверка — прямо перед записью снимков и писем на провод *)
		ok := VG.Flush(); k := VN.Flush();
		INC(tFlush, Services.Ticks() - t0)	(* журнал и снимки — потом письма на провод *)
	END Pass;

	PROCEDURE Warm;
	(* Разогрев таблиц: по ячейке на каждого муравья на этом узле — все, какие прогон когда-либо
	   создаст (ячейка ушедшего остаётся, ключ муравья на узле один). Первый приход чужого муравья
	   создаёт ячейку, и таблица ключей ActorVGrain (каталог, номера кусков, плиты ActorV) на
	   пике растёт посреди счёта: выделения, число и момент которых зависят от порядка приходов.
	   Пустая ячейка (flags = 0) в счёт и в аудит не входит; Resume ей — пустая операция. *)
		VAR a, j: INTEGER; id: VG.Id; rm: Resume; ok: BOOLEAN;
	BEGIN
		rm.tag := 0; j := 0;
		FOR a := 0 TO ants - 1 DO
			IF Home(a, idx, id) THEN ok := VG.Tell(id, rm) END;
			INC(j); IF j = 5000 THEN j := 0; Pass(0) END
		END;
		FOR j := 1 TO 30 DO Pass(1) END
	END Warm;

	PROCEDURE Start;
	(* каждому своему муравью — первый ход; пачками *)
		VAR a, j, z: INTEGER; g: Go; id: VG.Id; ok: BOOLEAN;
	BEGIN
		g.round := rounds;	(* разогрев: по письму-пустышке каждому другому узлу — соединения открыты до счёта выделений *)
		FOR a := 0 TO n - 1 DO
			IF (a # idx) & Home(ants + idx, a * (zones DIV n), id) THEN ok := VG.Tell(id, g) END
		END;
		FOR j := 1 TO 30 DO Pass(1) END;
		IF ~fail THEN Warm END;
		g.round := 0; a := idx; j := 0;
		IF fail THEN
			FOR a := 0 TO ants - 1 DO
				z := a MOD zones;
				IF local[z] THEN
					IF Home(a, z, id) THEN ok := VG.Tell(id, g) ELSE INC(noHome) END;
					INC(j); IF j = 5000 THEN j := 0; Pass(0) END
				END
			END
		ELSE
			WHILE a < ants DO
				IF Home(a, idx, id) THEN ok := VG.Tell(id, g) ELSE INC(noHome) END;
				INC(j); INC(a, n);
				IF j = 5000 THEN j := 0; Pass(0) END
			END
		END
	END Start;

	PROCEDURE Audit;
	(* живые муравьи узла: число, сумма номеров, ходов, донесённого, вне зоны; номера — в файл *)
		VAR pos, cnt, outside, bad, i, d: INTEGER; key: LONGINT; ant, steps, got, ids: LONGINT; id: VG.Id; g: Get; s: ARRAY 256 OF CHAR;
			buf: POINTER TO ARRAY OF SHORTCHAR; nb: INTEGER; dg: ARRAY 12 OF SHORTCHAR; z: INTEGER;
	BEGIN
		cnt := 0; outside := 0; bad := 0; ids := 0; steps := 0; got := 0; pos := 0; nb := 0;
		NEW(buf, 8 * ants + 64);
		WHILE VG.NextActive(kind, pos, key) DO
			VG.IdOf(kind, key, id);
			IF VG.With(id, g) & (g.a.flags # 0) & ~(fGone IN BITS(g.a.flags MOD 256)) THEN
				ant := AntOf(key);
				INC(cnt); INC(ids, ant); INC(steps, g.a.steps); INC(got, g.a.brought);
				z := g.a.zone MOD 256;
				IF (ZoneOf(g.a.x) # z) OR ~local[z] THEN INC(outside) END;
				IF g.a.steps # rounds THEN INC(bad) END;
				IF nb + 12 < LEN(buf) THEN
					i := 0; d := SHORT(ant); REPEAT dg[i] := SHORT(CHR(ORD("0") + d MOD 10)); d := d DIV 10; INC(i) UNTIL d = 0;
					WHILE i > 0 DO DEC(i); buf[nb] := dg[i]; INC(nb) END;
					buf[nb] := 0AX; INC(nb)
				END
			END
		END;
		s := ""; Cat(s, cnt); Cat(s, ids); Cat(s, steps); Cat(s, got); Cat(s, outside); Cat(s, bad);
		PutRaw(role + ".ids", buf^, nb);
		Put(role + ".audit", s)
	END Audit;

	PROCEDURE Finished (): INTEGER;
	(* живых муравьёв узла, прошедших все ходы *)
		VAR pos, c: INTEGER; key: LONGINT; id: VG.Id; g: Get;
	BEGIN
		c := 0; pos := 0;
		WHILE VG.NextActive(kind, pos, key) DO
			VG.IdOf(kind, key, id);
			IF VG.With(id, g) & (g.a.flags # 0) & ~(fGone IN BITS(g.a.flags MOD 256)) & (g.a.steps >= rounds) THEN INC(c) END
		END;
		RETURN c
	END Finished;

	(* --- потеря узла и подъём его муравьёв ---------------------------------------------- *)

	PROCEDURE AddTo (VAR a: Keys; key: LONGINT; VAR c: INTEGER);
		VAR nk: Keys; i: INTEGER;
	BEGIN
		IF (a = NIL) OR (c = LEN(a)) THEN
			IF a = NIL THEN NEW(nk, 1024) ELSE NEW(nk, 2 * c) END;
			FOR i := 0 TO c - 1 DO nk[i] := a[i] END; a := nk
		END;
		a[c] := key; INC(c)
	END AddTo;

	PROCEDURE AddKey (key: LONGINT; VAR c: INTEGER);
	BEGIN
		AddTo(kickKeys, key, c)
	END AddKey;

	PROCEDURE Pending;
	(* ключи, у которых снимок в своём хранилище, а ячейки нет: поднятые из снимков погибшего. Список
	   собирается, пока письма в эти ключи ещё не идут (все приостановлены), и получает Resume — позже *)
		VAR pos: INTEGER; key: LONGINT; id: VG.Id;
	BEGIN
		npend := 0; pos := 0;
		WHILE ownSt.Next(kno, pos, key) DO VG.IdOf(kind, key, id); IF ~VG.Active(id) THEN AddTo(pend, key, npend) END END
	END Pending;

	PROCEDURE Adopt;
	(* усыновитель: снимки погибшего — слоем хранилища; Rebalance отдаёт чужие ключи, свои — себе *)
		VAR res, len, ver, c, pos, i, j, moved: INTEGER; key: LONGINT; ch: BOOLEAN; tmp: ARRAY 64 OF BYTE; path: ARRAY 512 OF CHAR;
			o: VN.Name; cnt: ARRAY maxN OF LONGINT; nm: ARRAY 12 OF CHAR; s: ARRAY 64 OF CHAR;
	BEGIN
		ch := VN.SetAlive(names[deadIdx], FALSE);
		FOR j := 0 TO n - 1 DO cnt[j] := 0 END;
		IF mut # mutNoAdopt THEN
			path := dir + "/" + names[deadIdx] + ".snap";
			extSt := VJ.OpenStore(path, res); ASSERT(res = VJ.ok, 120);
			ASSERT((extSt.TypeNo(kindName) = kno) & (extSt.TypeNo(typeName) = ownSt.TypeNo(typeName)), 121);
			lay.ext := extSt;
			pos := 0;	(* сколько снимков уйдёт каждому узлу: он ждёт столько *)
			WHILE extSt.Next(kno, pos, key) DO
				VN.OwnerOf(key, o); FOR j := 0 TO n - 1 DO IF o = names[j] THEN INC(cnt[j]) END END
			END
		END;
		moved := VN.Rebalance();	(* чужие ключи слоя — снимками новым владельцам (TakeOut, PutIn там) *)
		IF extSt # NIL THEN
			c := 0; pos := 0;
			WHILE extSt.Next(kno, pos, key) DO AddKey(key, c) END;
			FOR i := 0 TO c - 1 DO
				IF VN.Here(kickKeys[i]) THEN
					IF VG.TakeOut(kind, kickKeys[i], tmp, len, ver) & VG.PutIn(kind, kickKeys[i], tmp, len, ver) THEN INC(rehomed) END
				END
			END
		END;
		Pending;
		FOR j := 0 TO n - 1 DO
			IF (j # idx) & (j # deadIdx) THEN
				NodeName(j, nm); s := role + ".ship" + nm; PutInt(s, cnt[j])
			END
		END;
		Put(role + ".upd", "1"); rc := rcWaitUpd
	END Adopt;

	PROCEDURE Notice (dd: INTEGER);
		VAR z, k: INTEGER; o: VN.Name;
	BEGIN
		tNotice := Services.Ticks(); deadIdx := dd; paused := TRUE;
		FOR z := 0 TO zones - 1 DO VN.OwnerOf(zkey[z], o); wasDead[z] := (o = names[dd]) END;
		adopter := -1; FOR k := n - 1 TO 0 BY -1 DO IF k # dd THEN adopter := k END END;
		IF idx = adopter THEN Adopt ELSE rc := rcWaitShip END
	END Notice;

	PROCEDURE WaitShip;
	(* не усыновитель: состав считается, когда снимки усыновителя дошли *)
		VAR c: LONGINT; nm: ARRAY 12 OF CHAR; s: ARRAY 64 OF CHAR; ch: BOOLEAN; moved: INTEGER;
	BEGIN
		NodeName(adopter, nm); s := nm + ".ship" + role;
		IF ReadInt(s, c) & (VN.movedIn >= c) THEN
			ch := VN.SetAlive(names[deadIdx], FALSE); moved := VN.Rebalance(); Pending;
			Put(role + ".upd", "1"); rc := rcWaitUpd
		END
	END WaitShip;

	PROCEDURE KickAll;
	(* Resume: ячейкам, поднятым из снимков (список Pending), и ушедшим ячейкам выживших, чей адресат жил на погибшем *)
		VAR c, pos, i: INTEGER; key: LONGINT; id: VG.Id; g: Get; rm: Resume;
	BEGIN
		FOR i := 0 TO npend - 1 DO VG.IdOf(kind, pend[i], id); IF VG.Tell(id, rm) THEN INC(kicked) END END;
		c := 0; pos := 0;
		WHILE VG.NextActive(kind, pos, key) DO
			VG.IdOf(kind, key, id);
			IF VG.With(id, g) & (g.a.flags # 0) & (fGone IN BITS(g.a.flags MOD 256)) & wasDead[ZoneOf(g.a.x)] THEN AddKey(key, c) END
		END;
		FOR i := 0 TO c - 1 DO
			VG.IdOf(kind, kickKeys[i], id); IF VG.Tell(id, rm) THEN INC(kicked) END
		END
	END KickAll;

	PROCEDURE CheckUpd;
		VAR k: INTEGER; nm: ARRAY 12 OF CHAR; s: ARRAY 64 OF CHAR; all: BOOLEAN;
	BEGIN
		all := TRUE;
		FOR k := 0 TO n - 1 DO
			IF k # deadIdx THEN NodeName(k, nm); s := nm + ".upd"; IF ~Exists(s) THEN all := FALSE END END
		END;
		IF all THEN
			UpdateLocal; KickAll; paused := FALSE; rc := rcDone;
			recMs := Services.Ticks() - tNotice; PutInt(role + ".recovered", recMs)
		END
	END CheckUpd;

	PROCEDURE CheckDead;
		VAR k: INTEGER; nm: ARRAY 12 OF CHAR; s: ARRAY 64 OF CHAR;
	BEGIN
		FOR k := 0 TO n - 1 DO
			IF k # idx THEN
				NodeName(k, nm); s := "dead" + nm; IF Exists(s) THEN Notice(k); RETURN END
			END
		END
	END CheckDead;

	(* --- обнаружение отказа --------------------------------------------------------------- *)

	PROCEDURE Decider (j: INTEGER): INTEGER;
	(* Кто объявляет узел j погибшим: младший из остальных. Он же усыновитель (Notice): решает тот,
	   кто и будет поднимать муравьёв; остальные приговор принимают, сами не объявляют. *)
	BEGIN
		IF j = 0 THEN RETURN 1 ELSE RETURN 0 END
	END Decider;

	PROCEDURE InitPulse;
	(* Ячейка-приёмник сердцебиения у каждого узла: ключ муравья ants + k в зоне, которой владеет k *)
		VAR k, z: INTEGER; o: VN.Name; ok: BOOLEAN;
	BEGIN
		FOR k := 0 TO n - 1 DO
			down[k] := FALSE; heard[k] := Services.Ticks();
			IF k # idx THEN
				FOR z := zones - 1 TO 0 BY -1 DO
					VN.OwnerOf(zkey[z], o); IF o = names[k] THEN ok := HomeZ(ants + k, z, pid[k]) END
				END
			END
		END;
		vDead := -1; selfFenced := FALSE; lastBeat := 0; prevTop := Services.Ticks();
		fenceName := "fence" + role
	END InitPulse;

	PROCEDURE Beat (op, dead: INTEGER);
	(* Пульс (или приговор о dead) каждому живому узлу, кроме себя и погибшего; кадр — сразу *)
		VAR k: INTEGER; pm: Pulse; ok: BOOLEAN;
	BEGIN
		pm.from := idx; pm.op := op; pm.dead := dead;
		FOR k := 0 TO n - 1 DO
			IF (k # idx) & (k # dead) & ~down[k] THEN ok := VG.Tell(pid[k], pm) END
		END;
		k := VN.Flush()
	END Beat;

	PROCEDURE Declare (j: INTEGER; silent: LONGINT);
	(* Решающий: вынос (файл) — до приговора, приговор — остальным выжившим, потом своё восстановление *)
		VAR f: ARRAY 32 OF CHAR;
	BEGIN
		f := "fence" + names[j]; Put(f, "1");
		Beat(opVerdict, j);
		PutInt(role + ".verdict", silent);
		Notice(j); down[j] := TRUE
	END Declare;

	PROCEDURE Detect;
		VAR k: INTEGER; now: LONGINT;
	BEGIN
		now := Services.Ticks();
		IF now - prevTop > detectMs DIV 2 THEN	(* сам стоял (SIGSTOP, долгий проход): чужую тишину не считаем *)
			gapMs := now - prevTop;
			FOR k := 0 TO n - 1 DO heard[k] := now END
		END;
		prevTop := now;
		IF now - lastBeat >= pulseMs THEN lastBeat := now; Beat(opPulse, -1) END;
		IF vDead >= 0 THEN
			k := vDead; vDead := -1;
			IF k = idx THEN selfFenced := TRUE; RETURN END;
			IF vFrom = Decider(k) THEN down[k] := TRUE; Notice(k); RETURN END
		END;
		IF mut = mutNoDetect THEN RETURN END;
		FOR k := 0 TO n - 1 DO
			IF (k # idx) & (Decider(k) = idx) & (now - heard[k] > detectMs) THEN Declare(k, now - heard[k]); RETURN END
		END
	END Detect;

	PROCEDURE Run*;
		VAR res, i, c: INTEGER; nm: VN.Name; d: ARRAY 12 OF CHAR; adr, host: ARRAY 64 OF CHAR; s: ARRAY 256 OF CHAR; ch, started, aud: BOOLEAN;
			t0, tStart, tLast, tWrite, lastMoves, wrMoves, allocs, a0, passes: LONGINT; gm: Go; am: Arrive; rm: Resume; pm: Pulse;
			st: VG.Store; path: ARRAY 512 OF CHAR; cp: ARRAY 512 OF SHORTCHAR;
	BEGIN
		GetPar("DIR", dir); GetPar("ROLE", role); GetPar("HOST", host); IF host = "" THEN host := "127.0.0.1" END;
		idx := GetInt("IDX", 0); n := GetInt("N", 1); ASSERT((n >= 1) & (n <= maxN), 20);
		i := GetInt("BASE", 7500); side := GetInt("SIDE", 512); rounds := GetInt("ROUNDS", 100);
		ants := GetInt("ANTS", 10000); mut := GetInt("MUT", -1);
		fail := GetInt("FAIL", 0) = 1; zk := GetInt("ZK", 8);
		detectMs := GetInt("DETECT", 0); IF ~fail THEN detectMs := 0 END;
		pulseMs := MAX(5, MIN(50, detectMs DIV 10)); gapMs := 0; pulsesIn := 0; selfFenced := FALSE; vDead := -1;
		width := (side + n - 1) DIV n; nest := side DIV 2;
		IF fail THEN
			ASSERT((ants < 65535) & (n * zk <= maxZ), 22);
			zones := n * zk; zwidth := side DIV zones; ASSERT(zwidth >= 1, 23)
		ELSE zones := n; zwidth := width
		END;
		c := side DIV 4;
		px[0] := nest - c; py[0] := nest - c; px[1] := nest + c; py[1] := nest - c;
		px[2] := nest - c; py[2] := nest + c; px[3] := nest + c; py[3] := nest + c;
		px[4] := nest; py[4] := nest - c; px[5] := nest; py[5] := nest + c;
		px[6] := nest - c; py[6] := nest; px[7] := nest + c; py[7] := nest;
		NEW(field, side * side);
		st := NIL; rc := rcIdle; paused := FALSE; cntFd := -1;
		IF fail THEN
			path := dir + "/" + role + ".cnt"; cp := SHORT(path$);
			cntFd := Libc.open(cp, Libc.O_RDWR + Libc.O_CREAT, {7, 8}); ASSERT(cntFd >= 0, 114)
		END;
		IF fail THEN
			path := dir + "/" + role + ".snap"; ownSt := VJ.OpenStore(path, res); ASSERT(res = VJ.ok, 112);
			path := dir + "/" + role + ".log"; logF := VJ.OpenLog(path, res); ASSERT(res = VJ.ok, 113);
			NEW(lay); lay.own := ownSt; lay.ext := NIL; st := lay
		END;
		VG.RegisterKind(kindName, sample, noTemp, st, kind, res); ASSERT(res = VG.ok, 100);
		IF fail THEN VG.SetLog(logF); VG.SetSnapEvery(kind, GetInt("SNAP", 1)); kno := ownSt.TypeNo(kindName) END;
		VN.Declare(gm, res); ASSERT(res = ActorV.ok, 102);
		VN.Declare(am, res); ASSERT(res = ActorV.ok, 103);
		VN.Declare(rm, res); ASSERT(res = ActorV.ok, 104);
		VN.Declare(pm, res); ASSERT(res = ActorV.ok, 105);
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
		IF fail THEN BuildZones END;
		UpdateLocal;
		IF detectMs > 0 THEN InitPulse END;
		Put(role + ".ready", "1");
		started := FALSE; aud := FALSE; tStart := 0; tLast := 0; tWrite := 0; lastMoves := 0; wrMoves := -1;
		allocs := 0; passes := 0; t0 := Services.Ticks();
		WHILE ~Exists("stop") & ~selfFenced & (Services.Ticks() - t0 < 600000) DO
			a0 := Kernel.AllocCount();
			IF ~paused & (ActorV.Ready() > 0) THEN Pass(0) ELSE Pass(1) END;
			INC(allocs, Kernel.AllocCount() - a0); INC(passes);
			IF fail & started THEN
				IF rc = rcIdle THEN IF detectMs > 0 THEN Detect ELSE CheckDead END
				ELSIF rc = rcWaitShip THEN WaitShip
				ELSIF rc = rcWaitUpd THEN CheckUpd
				END
			END;
			IF moves # lastMoves THEN lastMoves := moves; tLast := Services.Ticks() END;
			IF ~started & Exists("go") THEN
				started := TRUE; tStart := Services.Ticks(); tLast := tStart;
				IF detectMs > 0 THEN InitPulse END;
				Start
			END;
			IF (moves # wrMoves) & (Services.Ticks() - tWrite >= 200) THEN
				wrMoves := moves; tWrite := Services.Ticks(); PutInt(role + ".moves", moves);
				IF fail & ~paused THEN PutInt(role + ".fin", Finished()) END
			END;
			IF ~aud & Exists("audit") THEN
				aud := TRUE; PutInt(role + ".moves", moves); Audit;
				s := ""; Cat(s, moves); Cat(s, sent); Cat(s, arrived); Cat(s, refused); Cat(s, noHome);
				Cat(s, allocs); Cat(s, tLast - tStart); Cat(s, passes);
				Cat(s, stale); Cat(s, fenced); Cat(s, resent); Cat(s, rehomed); Cat(s, kicked); Cat(s, recMs); Cat(s, why); Cat(s, tPoll); Cat(s, tRun); Cat(s, tFlush);
				Put(role + ".stat", s);
				PutInt(role + ".width", ORD(w.widths))
			END
		END;
		IF selfFenced THEN
			s := ""; Cat(s, moves); Cat(s, gapMs); Cat(s, pulsesIn); Put(role + ".fenced", s)
		END;
		VT.Shutdown(w);
		Put(role + ".done", "1")
	END Run;

BEGIN
	dxs[0] := 1; dys[0] := 0; dxs[1] := 1; dys[1] := 1; dxs[2] := 0; dys[2] := 1; dxs[3] := -1; dys[3] := 1;
	dxs[4] := -1; dys[4] := 0; dxs[5] := -1; dys[5] := -1; dxs[6] := 0; dys[6] := -1; dxs[7] := 1; dys[7] := -1
END Actor_devVAntsNet.
