MODULE Actor_devVAnts;
(** Муравьи на виртуальных акторах ActorVGrain (docs/vactors-plan.md, шаг 7).

	Каждый муравей — виртуальный актор вида "vant": адрес — номер муравья
	(ключ = номер + 1), состояние — запись Ant без указателей, 20 байт:
	клетка, направление последнего хода, флаги (ноша, рождён), место с
	едой, зерно случайного ряда, счётчики ходов и принесённого. Ход —
	письмо Go; драйвер (Wake) пишет его каждому муравью диапазона.

	Поведение — как у ObxAnts по смыслу: муравей без ноши идёт к своему
	месту с едой (одно из восьми на кольце вокруг гнезда), берёт еду рядом
	с ним и несёт её в гнездо в середине поля; в среднем каждый третий ход
	— разведка: без ноши — в соседнюю клетку с самым сильным феромоном
	(Sniff; феромона нет — наугад), с ношей — наугад. Муравей с ношей
	оставляет феромон в клетке, куда пришёл; Evaporate ослабляет весь
	феромон поля на единицу (драйвер — раз за обход).

	Поле феромонов — один массив байт в куче (side * side), а не актор
	на клетку и не память вне кучи. Почему (обратимо): в массиве байт нет
	указателей — сборщик его не просматривает, пауза от него не растёт
	(как у памяти вне кучи), а модулю не нужен SYSTEM; клетка-актор
	стоила бы письма на каждый запах и сотни байт ячейки на клетку.
	Поле до 16384 * 16384 (256 МБ, предел объекта кучи 2 ГБ). Вынести
	поле в память вне кучи или в актор-клетки — заменить Cell/Sniff/
	Evaporate, поведение муравья не меняется.

	Горячий путь (Handle, Wake без подъёма из хранилища) не выделяет
	объектов кучи: состояние — ячейка ActorVGrain вне кучи, письмо — запись
	на стеке, поле — готовый массив. Модуль SYSTEM не импортирует. *)

	IMPORT ActorV, VG := ActorVGrain;

	CONST
		maxSide* = 16384;
		places* = 8;	(** мест с едой *)
		deposit* = 32;	(** феромона за ход муравья с ношей *)
		runEvery = 65536;	(* Wake: ActorV.Run после стольких писем *)

		fCarry = 0; fBorn = 1;	(* биты флагов *)

		(** порчи — только для тестов (переменная среды VANTS_MUT в тестах) *)
		mutNoDeposit* = 0;	(** муравей с ношей не оставляет феромона *)
		mutKeepCarry* = 1;	(** в гнезде ноша не снимается *)
		mutNoPick* = 2;	(** у места с едой ноша не берётся *)
		mutIgnoreScent* = 3;	(** разведка не смотрит на феромон *)
		mutNoEvaporate* = 4;	(** Evaporate не ослабляет феромон *)
		mutNoClamp* = 5;	(** ход за край поля не отсекается *)
		mutNoCount* = 6;	(** ход не считается в steps муравья *)

	TYPE
		(** Состояние муравья: 20 байт, раскладка одна на i386 и amd64. *)
		Ant* = RECORD (VG.State)
			x-, y-: SHORTINT;	(** клетка *)
			dir-, flags-, place-, pad-: BYTE;	(** dir 0..7; flags: ноша, рождён *)
			seed-, steps-, brought-: INTEGER	(** зерно; ходов; донесено до гнезда *)
		END;

		(** Ход: одно письмо — один шаг муравья. *)
		Go* = RECORD (ActorV.Msg) round*: INTEGER END;

		(** Для тестов: поставить муравья в клетку с ношей или без. *)
		Put* = RECORD (ActorV.Msg) x*, y*, carry*: INTEGER END;

		Get = RECORD (ActorV.Visitor) a: Ant END;

	VAR
		kind-: VG.Kind;	(** вид "vant"; NIL до Init *)
		side-: INTEGER;	(** сторона поля *)
		nest-: INTEGER;	(** клетка гнезда по обеим осям *)
		moves-, picked-, brought-, refused-: LONGINT;	(** ходов; взято еды; донесено; Tell отказал *)
		mutations*: SET;
		field: POINTER TO ARRAY OF BYTE;
		px, py: ARRAY places OF INTEGER;
		dxs, dys: ARRAY 8 OF INTEGER;
		sample: Ant; noTemp: VG.NoTemp;

	(* --- поле ----------------------------------------------------------------------- *)

	PROCEDURE Scent* (x, y: INTEGER): INTEGER;
	(** Пред: клетка на поле. Пост: феромон 0..255. *)
	BEGIN
		RETURN field[y * side + x] MOD 256
	END Scent;

	PROCEDURE SetScent* (x, y, v: INTEGER);
	(** Для тестов. Пред: клетка на поле, 0 <= v <= 255. *)
	BEGIN
		field[y * side + x] := SHORT(SHORT(v))
	END SetScent;

	PROCEDURE ScentTotal* (): LONGINT;
	(** Пост: сумма феромона по полю. *)
		VAR i: INTEGER; s: LONGINT;
	BEGIN
		s := 0; FOR i := 0 TO LEN(field^) - 1 DO INC(s, field[i] MOD 256) END;
		RETURN s
	END ScentTotal;

	PROCEDURE Evaporate*;
	(** Весь феромон поля слабеет на единицу. *)
		VAR i: INTEGER;
	BEGIN
		IF mutNoEvaporate IN mutations THEN RETURN END;
		FOR i := 0 TO LEN(field^) - 1 DO
			IF field[i] # 0 THEN field[i] := SHORT(SHORT(field[i] MOD 256 - 1)) END
		END
	END Evaporate;

	PROCEDURE Clamp (v: INTEGER): INTEGER;
	BEGIN
		IF mutNoClamp IN mutations THEN RETURN v END;
		IF v < 0 THEN RETURN 0 ELSIF v >= side THEN RETURN side - 1 ELSE RETURN v END
	END Clamp;

	PROCEDURE Sign (d: INTEGER): INTEGER;
	BEGIN
		IF d > 0 THEN RETURN 1 ELSIF d < 0 THEN RETURN -1 ELSE RETURN 0 END
	END Sign;

	PROCEDURE Sniff* (x, y, r: INTEGER; OUT d: INTEGER);
	(** Разведка из клетки (x, y): направление 0..7 к соседу с самым сильным
		феромоном; феромона рядом нет — r MOD 8. *)
		VAR i, nx, ny, best, v: INTEGER;
	BEGIN
		d := r MOD 8;
		IF mutIgnoreScent IN mutations THEN RETURN END;
		best := 0;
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

	PROCEDURE Place* (p: INTEGER; OUT x, y: INTEGER);
	(** Пост: клетка места с едой p (0..places-1). *)
	BEGIN
		x := px[p]; y := py[p]
	END Place;

	(* --- муравей -------------------------------------------------------------------- *)

	PROCEDURE Next (VAR seed: INTEGER): INTEGER;
	(* ЛКГ на 32 битах (заворот умножения INTEGER одинаков на i386 и amd64); 0..32767 *)
	BEGIN
		seed := seed * 1103515245 + 12345;
		RETURN seed DIV 65536 MOD 32768
	END Next;

	PROCEDURE Born (VAR s: Ant; key: LONGINT);
		VAR seed: INTEGER;
	BEGIN
		seed := SHORT(key MOD 40000000H) + SHORT(key DIV 40000000H MOD 40000000H) * 31 + 1;
		s.x := SHORT(Next(seed) MOD side); s.y := SHORT(Next(seed) MOD side);
		s.place := SHORT(SHORT(Next(seed) MOD places)); s.dir := SHORT(SHORT(Next(seed) MOD 8));
		s.seed := seed; s.flags := SHORT(SHORT(ORD({fBorn})))
	END Born;

	PROCEDURE Step (VAR s: Ant; key: LONGINT);
	(* поля состояния — в локальные: параметр-поле записи на краю отображения
	   компилятор amd64 читает 8 байтами (current-tasks, шаг 3) *)
		VAR x, y, tx, ty, dx, dy, d, r, seed, i: INTEGER; fl: SET;
	BEGIN
		IF s.flags = 0 THEN Born(s, key) END;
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
		IF fCarry IN fl THEN
			IF ~(mutNoDeposit IN mutations) THEN
				i := y * side + x; field[i] := SHORT(SHORT(MIN(255, field[i] MOD 256 + deposit)))
			END;
			IF (x = nest) & (y = nest) THEN
				IF ~(mutKeepCarry IN mutations) THEN EXCL(fl, fCarry) END;
				INC(s.brought); INC(brought)
			END
		ELSIF (ABS(x - tx) <= 1) & (ABS(y - ty) <= 1) & ~(mutNoPick IN mutations) THEN
			INCL(fl, fCarry); INC(picked)
		END;
		s.x := SHORT(x); s.y := SHORT(y); s.seed := seed; s.flags := SHORT(SHORT(ORD(fl)));
		IF ~(mutNoCount IN mutations) THEN INC(s.steps) END;
		INC(moves)
	END Step;

	PROCEDURE (VAR s: Ant) Handle* (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR fl: SET;
	BEGIN
		WITH m: Go DO Step(s, self.key)
		| m: Put DO
			IF s.flags = 0 THEN Born(s, self.key) END;
			s.x := SHORT(m.x); s.y := SHORT(m.y); fl := BITS(s.flags MOD 256);
			IF m.carry # 0 THEN INCL(fl, fCarry) ELSE EXCL(fl, fCarry) END;
			s.flags := SHORT(SHORT(ORD(fl)))
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Ant)
	END Do;

	(* --- драйвер -------------------------------------------------------------------- *)

	PROCEDURE Key* (ant: INTEGER): LONGINT;
	BEGIN
		RETURN LONG(ant) + 1
	END Key;

	PROCEDURE Id* (ant: INTEGER; OUT id: VG.Id);
	BEGIN
		VG.IdOf(kind, Key(ant), id)
	END Id;

	PROCEDURE Wake* (from, to, round: INTEGER): INTEGER;
	(** Письмо Go муравьям from .. to-1 и ActorV.Run (каждые 65536 писем и в
		конце). Выгруженный муравей поднимается (из хранилища вида).
		Пост: писем разобрано; отказы Tell — в refused. *)
		VAR i, k: INTEGER; m: Go; id: VG.Id;
	BEGIN
		m.round := round; k := 0;
		FOR i := from TO to - 1 DO
			VG.IdOf(kind, Key(i), id);
			IF ~VG.Tell(id, m) THEN INC(refused) END;
			IF (i - from) MOD runEvery = runEvery - 1 THEN INC(k, ActorV.Run(-1)) END
		END;
		INC(k, ActorV.Run(-1));
		RETURN k
	END Wake;

	PROCEDURE Look* (ant: INTEGER; OUT a: Ant): BOOLEAN;
	(** Пост: TRUE — муравей поднят, a — его состояние. *)
		VAR g: Get; id: VG.Id;
	BEGIN
		Id(ant, id);
		IF VG.With(id, g) THEN a := g.a; RETURN TRUE END;
		RETURN FALSE
	END Look;

	PROCEDURE Sums* (from, to: INTEGER; OUT up: INTEGER; OUT steps, got: LONGINT; OUT outside: INTEGER);
	(** Сверка поднятых муравьёв from .. to-1: сколько поднято, сумма ходов и
		принесённого, сколько стоит вне поля. *)
		VAR i: INTEGER; a: Ant;
	BEGIN
		up := 0; steps := 0; got := 0; outside := 0;
		FOR i := from TO to - 1 DO
			IF Look(i, a) THEN
				INC(up); INC(steps, a.steps); INC(got, a.brought);
				IF (a.x < 0) OR (a.x >= side) OR (a.y < 0) OR (a.y >= side) THEN INC(outside) END
			END
		END
	END Sums;

	PROCEDURE Reset*;
	(** Счётчики в ноль, феромон в ноль. *)
		VAR i: INTEGER;
	BEGIN
		moves := 0; picked := 0; brought := 0; refused := 0;
		IF field # NIL THEN FOR i := 0 TO LEN(field^) - 1 DO field[i] := 0 END END
	END Reset;

	PROCEDURE Init* (sideCells: INTEGER; store: VG.Store; OUT res: INTEGER);
	(** Поле sideCells * sideCells, вид "vant" с хранилищем store (NIL — без
		журнала: выгрузка забывает муравья). Второй вызов — новое поле, вид
		прежний (store не меняется).
		Пред: 16 <= sideCells <= maxSide — 20.
		Пост: res = VG.ok или отказ RegisterKind. *)
		VAR r: INTEGER; m: Go; p: Put;
	BEGIN
		ASSERT((sideCells >= 16) & (sideCells <= maxSide), 20);
		side := sideCells; nest := side DIV 2;
		r := side DIV 4;
		px[0] := nest - r; py[0] := nest - r; px[1] := nest + r; py[1] := nest - r;
		px[2] := nest - r; py[2] := nest + r; px[3] := nest + r; py[3] := nest + r;
		px[4] := nest; py[4] := nest - r; px[5] := nest; py[5] := nest + r;
		px[6] := nest - r; py[6] := nest; px[7] := nest + r; py[7] := nest;
		NEW(field, side * side);
		Reset;
		res := VG.ok;
		IF kind = NIL THEN
			VG.RegisterKind("vant", sample, noTemp, store, kind, res);
			IF res = VG.ok THEN
				VG.SetIdle(kind, 1);
				ActorV.RegisterMsg(m, r); ActorV.RegisterMsg(p, r)
			END
		END
	END Init;

BEGIN
	dxs[0] := 1; dys[0] := 0; dxs[1] := 1; dys[1] := 1; dxs[2] := 0; dys[2] := 1; dxs[3] := -1; dys[3] := 1;
	dxs[4] := -1; dys[4] := 0; dxs[5] := -1; dys[5] := -1; dxs[6] := 0; dys[6] := -1; dxs[7] := 1; dys[7] := -1
END Actor_devVAnts.
