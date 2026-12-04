MODULE Actor_devVGrain;
(** Тесты виртуальных акторов ActorVGrain (опытный модуль). SYSTEM — только
	чтобы сложить снимок старой версии руками (TestOldVersionIsConverted и
	соседи) и прочитать переменную среды VGRAIN_MUT: номер порчи
	ActorVGrain.mutations на весь прогон (проверка, что тесты её ловят). *)

	IMPORT SYSTEM, Kernel, Console, Strings, Services, Os, ActorV, VG := ActorVGrain, UnitAssert;

	TYPE
		Acc = RECORD (VG.State)
			n, sum, started, got, ansId, rid: INTEGER;
			total: LONGINT	(* поле от 8 байт — со смещения 24 *)
		END;
		OldAcc = RECORD (VG.State) n, sum: INTEGER END;	(* версия 0 *)
		Tmp = RECORD (VG.Temp) seen, hits: INTEGER END;

		PtrSt = RECORD (VG.State) p: ANYPTR END;
		PtrTmp = RECORD (VG.Temp) p: ANYPTR END;
		BadSt = RECORD (VG.State) i: INTEGER; l: LONGINT END;

		Add = RECORD (ActorV.Msg) x: INTEGER END;
		SetTmp = RECORD (ActorV.Msg) x: INTEGER END;
		Peek = RECORD (ActorV.Msg) END;
		Info = RECORD (ActorV.Msg) n, sum, seen, started, got, rid: INTEGER END;
		Boom = RECORD (ActorV.Msg) END;
		AskIn = RECORD (ActorV.Msg) pad, pad2: INTEGER; to: VG.Id END;	(* Id — 16 байт с LONGINT: со смещения 8 *)
		ReqTo = RECORD (ActorV.Msg) ms, pad: INTEGER; to: VG.Id END;
		Q = RECORD (ActorV.Msg) x: INTEGER END;
		Ans = RECORD (ActorV.Msg) x: INTEGER END;

		Up = POINTER TO RECORD (VG.Converter) END;

		Get = RECORD (ActorV.Visitor) a: Acc END;

	VAR
		acc, nj: VG.Kind;
		st: VG.MemStore;
		sample: Acc; tmp: Tmp; noTemp: VG.NoTemp;
		nextKey: LONGINT;
		inAsk, afterAsk: BOOLEAN;

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR i: Info; a: Ans; q: Q; ok: BOOLEAN; x: Ans; id: INTEGER;
	BEGIN
		WITH m: ActorV.Started DO INC(s.started)
		| m: Add DO INC(s.n); INC(s.sum, m.x); INC(s.total, m.x); INC(t(Tmp).hits)
		| m: SetTmp DO t(Tmp).seen := m.x
		| m: Peek DO
			i.n := s.n; i.sum := s.sum; i.seen := t(Tmp).seen; i.started := s.started; i.got := s.got; i.rid := s.rid;
			ok := ActorV.Reply(i)
		| m: Boom DO HALT(77)
		| m: AskIn DO inAsk := TRUE; q.x := 1; ok := VG.Ask(m.to, q, 100, x); afterAsk := TRUE
		| m: ReqTo DO q.x := 21; ok := VG.Request(m.to, q, m.ms, id); s.rid := id
		| m: Q DO IF self.key >= 0 THEN a.x := 2 * m.x; ok := ActorV.Reply(a) END
		| m: Ans DO s.got := m.x; s.ansId := ActorV.RequestId(m)
		| m: ActorV.Timeout DO s.got := -1; s.ansId := m.id
		ELSE
		END
	END Handle;

	PROCEDURE (VAR s: OldAcc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	END Handle;

	PROCEDURE (VAR s: PtrSt) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	END Handle;

	PROCEDURE (VAR s: BadSt) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	END Handle;

	PROCEDURE (u: Up) Convert (IN old: VG.State; VAR s: VG.State): BOOLEAN;
	BEGIN
		WITH old: OldAcc DO
			WITH s: Acc DO s.n := old.n; s.sum := 10 * old.sum; RETURN TRUE
			ELSE RETURN FALSE
			END
		ELSE RETURN FALSE
		END
	END Convert;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Acc)
	END Do;

	(* --- помощники ------------------------------------------------------------------ *)

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE NewId (k: VG.Kind; OUT id: VG.Id);
	BEGIN
		INC(nextKey); VG.IdOf(k, nextKey, id)
	END NewId;

	PROCEDURE Send (IN id: VG.Id; x: INTEGER);
		VAR m: Add;
	BEGIN
		m.x := x; UnitAssert.True(VG.Tell(id, m), "письмо принято")
	END Send;

	PROCEDURE Look (IN id: VG.Id; OUT i: Info);
		VAR p: Peek;
	BEGIN
		i.n := -1;
		UnitAssert.True(VG.Ask(id, p, 1000, i), "Ask ответил")
	END Look;

	PROCEDURE Snap (IN id: VG.Id; OUT a: Acc): BOOLEAN;
		VAR g: Get;
	BEGIN
		IF VG.With(id, g) THEN a := g.a; RETURN TRUE END;
		RETURN FALSE
	END Snap;

	PROCEDURE PutSnap (key: LONGINT; IN typeName: ARRAY OF CHAR; version, n, sum, len: INTEGER);
	(* Снимок вида acc руками: заголовок и запись OldAcc (len байт). *)
		VAR b: ARRAY 64 OF BYTE; i: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(b) - 1 DO b[i] := 0 END;
		SYSTEM.PUT(SYSTEM.ADR(b[0]), st.TypeNo(typeName)); SYSTEM.PUT(SYSTEM.ADR(b[4]), version);
		SYSTEM.PUT(SYSTEM.ADR(b[8]), len); SYSTEM.PUT(SYSTEM.ADR(b[24]), n); SYSTEM.PUT(SYSTEM.ADR(b[28]), sum);
		UnitAssert.True(st.Put(st.TypeNo("acc"), key, b, 24 + len), "снимок положен")
	END PutSnap;

	PROCEDURE EnvMut (): SET;
		VAR n: LONGINT;
	BEGIN
		n := Os.hook.EnvInt("VGRAIN_MUT");
		IF n < 0 THEN RETURN {} END;
		RETURN {SHORT(n)}
	END EnvMut;

	PROCEDURE Setup*;
		VAR res: INTEGER; up: Up; old: OldAcc;
	BEGIN
		Drain;
		VG.mutations := EnvMut();
		IF acc = NIL THEN
			st := VG.NewMemStore();
			VG.RegisterKind("acc", sample, tmp, st, acc, res); ASSERT(res = VG.ok, 100);
			VG.SetIdle(acc, 2); VG.SetVersion(acc, 1);
			NEW(up); VG.AddConverter(acc, 0, old, up, res); ASSERT(res = VG.ok, 101);
			VG.RegisterKind("nj", sample, tmp, NIL, nj, res); ASSERT(res = VG.ok, 102);
			VG.SetIdle(nj, 1);
			nextKey := 1000
		END
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Drain; VG.mutations := {}
	END Teardown;

	(* --- подъём и таблица ----------------------------------------------------------- *)

	PROCEDURE TestFirstLetterActivates*;
		VAR id: VG.Id; i: Info; a0: LONGINT;
	BEGIN
		NewId(acc, id); a0 := acc.activations;
		UnitAssert.True(~VG.Active(id), "до письма актора нет");
		Send(id, 5); Send(id, 7);
		UnitAssert.True(VG.Active(id), "поднят первым письмом");
		UnitAssert.EqualInt(1, SHORT(acc.activations - a0), "один подъём на два письма");
		Drain; Look(id, i);
		UnitAssert.EqualInt(2, i.n, "оба письма");
		UnitAssert.EqualInt(12, i.sum, "сумма");
		UnitAssert.EqualInt(1, i.started, "Started один раз")
	END TestFirstLetterActivates;

	PROCEDURE TestKeyTableKeepsChainsOnRemove*;
	(* 20 000 ключей; выгружается каждый нечётный; чётные находятся без
	   нового подъёма, число поднятых сходится. *)
		CONST n = 20000;
		VAR ids: POINTER TO ARRAY OF VG.Id; i, act0, found: INTEGER; a0: LONGINT; a: Acc; s: ARRAY 24 OF CHAR;
	BEGIN
		NEW(ids, n); act0 := acc.active;
		FOR i := 0 TO n - 1 DO	(* ключи-хеши: соседи по цепочкам таблицы есть *)
			INC(nextKey); Strings.IntToString(nextKey, s); VG.IdOf(acc, VG.KeyOf(s), ids[i]); Send(ids[i], i)
		END;
		Drain;
		UnitAssert.EqualInt(act0 + n, acc.active, "все подняты");
		FOR i := 1 TO n - 1 BY 2 DO UnitAssert.True(VG.Passivate(ids[i]), "выгружен") END;
		Drain;
		UnitAssert.EqualInt(act0 + n DIV 2, acc.active, "поднятых вдвое меньше");
		a0 := acc.activations; found := 0;
		FOR i := 0 TO n - 1 BY 2 DO IF VG.Active(ids[i]) & Snap(ids[i], a) & (a.sum = i) THEN INC(found) END END;
		UnitAssert.EqualInt(n DIV 2, found, "чётные на месте со своим состоянием");
		FOR i := 0 TO n - 1 BY 2 DO Send(ids[i], 1) END;
		UnitAssert.EqualInt(0, SHORT(acc.activations - a0), "письма чётным без нового подъёма");
		FOR i := 1 TO n - 1 BY 2 DO UnitAssert.True(~VG.Active(ids[i]), "нечётные выгружены") END;
		FOR i := 0 TO n - 1 DO IF VG.Passivate(ids[i]) THEN END END;
		Drain
	END TestKeyTableKeepsChainsOnRemove;

	PROCEDURE TestKeyTableGrowsByChunks*;
	(* 150 000 последовательных ключей: таблица делится на куски (десятки делений, каталог
	   удваивается несколько раз); каждый ключ находится без нового подъёма, после выгрузки
	   каждого третьего остальные на месте, выгруженные поднимаются заново ровно по разу. *)
		CONST n = 150000;
		VAR ids: POINTER TO ARRAY OF VG.Id; i, act0, found: INTEGER; a0: LONGINT; a: Acc;
	BEGIN
		NEW(ids, n); act0 := acc.active; a0 := acc.activations;
		FOR i := 0 TO n - 1 DO INC(nextKey, 7); VG.IdOf(acc, nextKey * 4096 + i MOD 3, ids[i]); Send(ids[i], i) END;
		Drain;
		UnitAssert.EqualInt(act0 + n, acc.active, "все подняты");
		UnitAssert.EqualInt(n, SHORT(acc.activations - a0), "по одному подъёму на ключ");
		a0 := acc.activations; found := 0;
		FOR i := 0 TO n - 1 DO IF VG.Active(ids[i]) & Snap(ids[i], a) & (a.sum = i) THEN INC(found) END END;
		UnitAssert.EqualInt(n, found, "все находятся со своим состоянием");
		FOR i := 0 TO n - 1 DO Send(ids[i], 1) END;
		UnitAssert.EqualInt(0, SHORT(acc.activations - a0), "письма без нового подъёма");
		FOR i := 0 TO n - 1 BY 3 DO UnitAssert.True(VG.Passivate(ids[i]), "выгружен") END;
		Drain;
		found := 0;
		FOR i := 0 TO n - 1 DO IF (i MOD 3 # 0) & VG.Active(ids[i]) THEN INC(found) END END;
		UnitAssert.EqualInt(n - (n + 2) DIV 3, found, "остальные на месте после сдвигов при удалении");
		a0 := acc.activations;
		FOR i := 0 TO n - 1 DO Send(ids[i], 1) END;
		UnitAssert.EqualInt((n + 2) DIV 3, SHORT(acc.activations - a0), "выгруженные подняты заново по разу");
		FOR i := 0 TO n - 1 DO IF VG.Passivate(ids[i]) THEN END END;
		Drain;
		UnitAssert.EqualInt(act0, acc.active, "после выгрузки всех — как было")
	END TestKeyTableGrowsByChunks;

	PROCEDURE TestKeyOfIsStable*;
		VAR a, b: ARRAY 2 OF CHAR;
	BEGIN
		a[0] := CHR(416H); a[1] := 0X; b[0] := CHR(516H); b[1] := 0X;
		UnitAssert.True(VG.KeyOf(a) # VG.KeyOf(b), "старший байт знака входит в ключ");
		UnitAssert.True(VG.KeyOf("alice") = VG.KeyOf("alice"), "та же строка — тот же ключ");
		UnitAssert.True(VG.KeyOf("alice") = 5326673366315188023, "FNV-1a 64 по байтам UTF-16LE");
		UnitAssert.True(VG.KeyOf("alice") # VG.KeyOf("alicf"), "разные строки — разные ключи");
		UnitAssert.True(VG.KeyOf("ab") # VG.KeyOf("ba"), "порядок знаков важен");
		UnitAssert.True(VG.KeyOf("") = -3750763034362895579, "пустая строка — начальное значение FNV-1a")
	END TestKeyOfIsStable;

	PROCEDURE TestStoreKeepsKindsApart*;
	(* MemStore: те же ключи двух видов — разные записи. Ключей много: таблицы долей плотные, и поиск ключа одного вида
	   проходит по цепочкам мимо записей того же ключа другого вида (ADR 0096: сверка вида в поиске таблицы). *)
		CONST n = 50000;
		VAR s: VG.MemStore; b: ARRAY 8 OF BYTE; i, len, wrong: INTEGER;
	BEGIN
		s := VG.NewMemStore(); wrong := 0;
		FOR i := 0 TO n - 1 DO b[0] := 1; UnitAssert.True(s.Put(1, i, b, 1), "записан вид 1") END;
		FOR i := 0 TO n - 1 DO IF s.Get(2, i, b, len) THEN INC(wrong) END END;
		UnitAssert.EqualInt(0, wrong, "ключей вида 2 нет");
		FOR i := 0 TO n - 1 DO b[0] := 2; UnitAssert.True(s.Put(2, i, b, 1), "записан вид 2") END;
		FOR i := 0 TO n - 1 DO
			b[0] := 0; IF ~s.Get(1, i, b, len) OR (b[0] # 1) THEN INC(wrong) END;
			b[0] := 0; IF ~s.Get(2, i, b, len) OR (b[0] # 2) THEN INC(wrong) END
		END;
		UnitAssert.EqualInt(0, wrong, "у каждого вида своя запись");
		UnitAssert.EqualInt(2 * n, s.count, "записей вдвое больше ключей")
	END TestStoreKeepsKindsApart;

	(* --- выгрузка и снимок ---------------------------------------------------------- *)

	PROCEDURE TestIdlePassivatesAndLetterReloads*;
		VAR id: VG.Id; i: Info; a0, p0: LONGINT; n: INTEGER;
	BEGIN
		NewId(acc, id); Send(id, 40); Send(id, 2); Drain;
		n := VG.Tick(acc, -1);
		UnitAssert.True(VG.Active(id), "один проход без писем — ещё поднят (idle = 2)");
		p0 := acc.passivations;
		n := VG.Tick(acc, -1);
		UnitAssert.True(~VG.Active(id), "два прохода без писем — выгружен");
		UnitAssert.True(acc.passivations > p0, "выгрузка посчитана");
		Drain;
		a0 := acc.loads;
		Send(id, 1); Drain; Look(id, i);
		UnitAssert.EqualInt(1, SHORT(acc.loads - a0), "подъём из снимка");
		UnitAssert.EqualInt(43, i.sum, "состояние вернулось и письмо добавилось");
		UnitAssert.EqualInt(3, i.n, "три письма");
		UnitAssert.EqualInt(2, i.started, "Started на каждый подъём")
	END TestIdlePassivatesAndLetterReloads;

	PROCEDURE TestLettersKeepActorUp*;
		VAR id: VG.Id; n: INTEGER;
	BEGIN
		NewId(acc, id); Send(id, 1); Drain;
		n := VG.Tick(acc, -1); Send(id, 1); Drain;
		n := VG.Tick(acc, -1);
		UnitAssert.True(VG.Active(id), "письмо в прошлом проходе держит актора");
		Send(id, 1);
		n := VG.Tick(acc, -1); n := VG.Tick(acc, -1);
		UnitAssert.True(VG.Active(id), "актор с письмом в ящике не выгружается");
		Drain;
		n := VG.Tick(acc, -1); n := VG.Tick(acc, -1);
		UnitAssert.True(~VG.Active(id), "без писем выгружен")
	END TestLettersKeepActorUp;

	PROCEDURE TestTempIsZeroAfterActivation*;
		VAR id: VG.Id; i: Info;
		VAR m: SetTmp;
	BEGIN
		NewId(acc, id); Send(id, 9);
		m.x := 55; UnitAssert.True(VG.Tell(id, m), "SetTmp");
		Drain; Look(id, i);
		UnitAssert.EqualInt(55, i.seen, "временная часть жива, пока актор поднят");
		UnitAssert.True(VG.Passivate(id), "выгружен"); Drain;
		Look(id, i);
		UnitAssert.EqualInt(0, i.seen, "после подъёма временная часть — нули");
		UnitAssert.EqualInt(9, i.sum, "сохраняемая часть из снимка")
	END TestTempIsZeroAfterActivation;

	PROCEDURE TestTempOfNewTenantIsZero*;
	(* Ячейка выгруженного актора с временной частью отдаётся другому ключу. *)
		VAR a, b: VG.Id; i: Info; m: SetTmp;
	BEGIN
		NewId(nj, a); m.x := 77; UnitAssert.True(VG.Tell(a, m), "SetTmp"); Drain;
		UnitAssert.True(VG.Passivate(a), "выгружен"); Drain;
		NewId(nj, b); Send(b, 1); Drain; Look(b, i);
		UnitAssert.EqualInt(0, i.seen, "новый жилец ячейки видит нули")
	END TestTempOfNewTenantIsZero;

	PROCEDURE TestKindWithoutJournalForgets*;
		VAR id: VG.Id; i: Info; n: INTEGER;
	BEGIN
		NewId(nj, id); Send(id, 5); Drain;
		n := VG.Tick(nj, -1);
		UnitAssert.True(~VG.Active(id), "idle = 1: выгружен за проход");
		Drain; Send(id, 1); Drain; Look(id, i);
		UnitAssert.EqualInt(1, i.sum, "вид без журнала начинает с нулей");
		UnitAssert.True(nj.saves = 0, "снимков нет")
	END TestKindWithoutJournalForgets;

	PROCEDURE TestPassivateWritesSnapshotBytes*;
		VAR id: VG.Id; b: ARRAY 64 OF BYTE; len, x, typeNo, ver: INTEGER; l: LONGINT;
	BEGIN
		NewId(acc, id); Send(id, 3); Send(id, 4); Drain;
		UnitAssert.True(VG.Passivate(id), "выгружен");
		UnitAssert.True(st.Get(st.TypeNo("acc"), id.key, b, len), "снимок в хранилище");
		UnitAssert.EqualInt(24 + SIZE(Acc), len, "заголовок 24 байта и запись");
		SYSTEM.GET(SYSTEM.ADR(b[0]), typeNo); SYSTEM.GET(SYSTEM.ADR(b[4]), ver);
		UnitAssert.EqualInt(st.TypeNo("Actor_devVGrain.Acc"), typeNo, "номер имени типа по словарю");
		UnitAssert.EqualInt(1, ver, "версия вида");
		SYSTEM.GET(SYSTEM.ADR(b[24 + 4]), x); UnitAssert.EqualInt(7, x, "сумма в байтах снимка");
		SYSTEM.GET(SYSTEM.ADR(b[24 + 24]), l); UnitAssert.True(l = 7, "LONGINT в байтах снимка")
	END TestPassivateWritesSnapshotBytes;

	PROCEDURE TestRestartReloadsSnapshot*;
		VAR id: VG.Id; i: Info; b: Boom; f0: LONGINT; m: SetTmp;
	BEGIN
		NewId(acc, id); Send(id, 5); Drain;
		UnitAssert.True(VG.Passivate(id), "выгружен со снимком"); Drain;
		Send(id, 3); m.x := 8; UnitAssert.True(VG.Tell(id, m), "SetTmp"); Drain;
		f0 := VG.Failures(acc);
		UnitAssert.True(VG.Tell(id, b), "Boom"); Drain;
		UnitAssert.EqualInt(1, SHORT(VG.Failures(acc) - f0), "трап посчитан");
		Look(id, i);
		UnitAssert.EqualInt(5, i.sum, "перезапуск поднял последний снимок");
		UnitAssert.EqualInt(0, i.seen, "временная часть после перезапуска — нули")
	END TestRestartReloadsSnapshot;

	(* --- версии и «чужие» ------------------------------------------------------------- *)

	PROCEDURE TestOldVersionIsConverted*;
		VAR id: VG.Id; i: Info; c0: LONGINT;
	BEGIN
		NewId(acc, id); PutSnap(id.key, "Actor_devVGrain.Acc", 0, 4, 6, SIZE(OldAcc));
		c0 := acc.converted;
		Send(id, 1); Drain; Look(id, i);
		UnitAssert.EqualInt(1, SHORT(acc.converted - c0), "перевод вызван");
		UnitAssert.EqualInt(61, i.sum, "старая сумма ×10 (перевод) и письмо");
		UnitAssert.EqualInt(5, i.n, "n из старой версии")
	END TestOldVersionIsConverted;

	PROCEDURE TestUnknownVersionIsAlien*;
		VAR id, other: VG.Id; m: Add; b: ARRAY 64 OF BYTE; len, x: INTEGER; a0: LONGINT;
	BEGIN
		NewId(acc, id); PutSnap(id.key, "Actor_devVGrain.Acc", 7, 4, 6, SIZE(Acc));
		a0 := acc.aliens;
		m.x := 1;
		UnitAssert.True(~VG.Tell(id, m), "версия без перевода — письмо отвергнуто");
		UnitAssert.EqualInt(VG.alien, VG.lastRes, "причина — чужой");
		UnitAssert.True(~VG.Active(id), "актор не поднят");
		UnitAssert.EqualInt(1, SHORT(acc.aliens - a0), "чужой посчитан");
		UnitAssert.True(st.Get(st.TypeNo("acc"), id.key, b, len), "байты на месте");
		SYSTEM.GET(SYSTEM.ADR(b[4]), x); UnitAssert.EqualInt(7, x, "версия в хранилище та же");
		UnitAssert.EqualInt(24 + SIZE(Acc), len, "длина та же");
		NewId(acc, other); Send(other, 2); Drain;
		UnitAssert.True(VG.Active(other), "остальные акторы работают")
	END TestUnknownVersionIsAlien;

	PROCEDURE TestForeignTypeIsAlien*;
		VAR id: VG.Id; m: Add;
	BEGIN
		NewId(acc, id); PutSnap(id.key, "Other.Type", 1, 4, 6, SIZE(Acc));
		m.x := 1;
		UnitAssert.True(~VG.Tell(id, m), "снимок другого типа — чужой");
		UnitAssert.EqualInt(VG.alien, VG.lastRes, "причина — чужой")
	END TestForeignTypeIsAlien;

	PROCEDURE TestStateChecksAtRegistration*;
		VAR k: VG.Kind; res: INTEGER; p: PtrSt; pt: PtrTmp; b: BadSt; old: OldAcc; up: Up;
	BEGIN
		VG.RegisterKind("p", p, noTemp, NIL, k, res);
		UnitAssert.EqualInt(VG.hasPointers, res, "указатель в состоянии — отказ");
		UnitAssert.True(k = NIL, "вида нет");
		VG.RegisterKind("pt", sample, pt, NIL, k, res);
		UnitAssert.EqualInt(VG.hasPointers, res, "указатель во временной части — отказ");
		VG.RegisterKind("b", b, noTemp, NIL, k, res);
		UnitAssert.EqualInt(VG.notPortable, res, "раскладка i386 # amd64 — отказ");
		NEW(up); VG.AddConverter(acc, 1, old, up, res);
		UnitAssert.EqualInt(VG.badVersion, res, "перевод в текущую версию — отказ")
	END TestStateChecksAtRegistration;

	(* --- запросы ------------------------------------------------------------------------ *)

	PROCEDURE TestRequestBetweenVirtuals*;
		VAR a, b: VG.Id; m: ReqTo; i: Info;
	BEGIN
		NewId(acc, a); NewId(acc, b);
		m.to := b; m.ms := 5000;
		UnitAssert.True(VG.Tell(a, m), "команда");
		Drain;
		UnitAssert.True(VG.Active(b), "запрос поднял адресата");
		Look(a, i);
		UnitAssert.EqualInt(42, i.got, "ответ пришёл письмом");
		UnitAssert.True(i.rid # 0, "номер запроса есть")
	END TestRequestBetweenVirtuals;

	PROCEDURE TestRequestTimesOut*;
		VAR a, b: VG.Id; m: ReqTo; i: Info; t: LONGINT;
	BEGIN
		NewId(acc, a); VG.IdOf(acc, -nextKey, b);	(* отрицательный ключ молчит *)
		m.to := b; m.ms := 20;
		UnitAssert.True(VG.Tell(a, m), "команда");
		t := Services.Ticks() + 100;
		WHILE Services.Ticks() < t DO Drain END;
		Look(a, i);
		UnitAssert.EqualInt(-1, i.got, "тайм-аут письмом")
	END TestRequestTimesOut;

	PROCEDURE TestAskFromOutside*;
		VAR id: VG.Id; q: Q; a: Ans; i: Info;
	BEGIN
		NewId(acc, id); q.x := 8;
		UnitAssert.True(VG.Ask(id, q, 1000, a), "Ask");
		UnitAssert.EqualInt(16, a.x, "ответ");
		UnitAssert.True(~VG.Ask(id, q, 1000, i), "ответ другого типа");
		UnitAssert.EqualInt(VG.wrongAnswer, VG.lastRes, "причина");
		VG.IdOf(acc, -nextKey - 5, id);
		UnitAssert.True(~VG.Ask(id, q, 20, a), "молчащий");
		UnitAssert.EqualInt(VG.askTimeout, VG.lastRes, "тайм-аут")
	END TestAskFromOutside;

	PROCEDURE TestAskInHandlerTraps*;
		VAR a, b: VG.Id; m: AskIn; f0: LONGINT;
	BEGIN
		NewId(acc, a); NewId(acc, b);
		inAsk := FALSE; afterAsk := FALSE; f0 := VG.Failures(acc);
		m.to := b; UnitAssert.True(VG.Tell(a, m), "команда");
		Drain;
		UnitAssert.True(inAsk, "обработчик дошёл до Ask");
		UnitAssert.True(~afterAsk, "Ask не вернулся");
		UnitAssert.EqualInt(1, SHORT(VG.Failures(acc) - f0), "трап в обработчике")
	END TestAskInHandlerTraps;

	(* --- выделения и сборщик --------------------------------------------------------- *)

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s)
	END Line;

	PROCEDURE TestProcNoAllocationsInSteadyState*;
	(* 10 000 ключей: письма, выгрузка, подъём из снимка, десять кругов —
	   ни одного объекта кучи после первого. *)
		CONST n = 10000;
		VAR ids: POINTER TO ARRAY OF VG.Id; i, j, k: INTEGER; a0, a1: LONGINT; m: Add; ok: BOOLEAN;
	BEGIN
		NEW(ids, n);
		FOR i := 0 TO n - 1 DO NewId(acc, ids[i]) END;
		m.x := 1;
		FOR j := 0 TO 11 DO
			IF j = 2 THEN a0 := Kernel.AllocCount() END;
			FOR i := 0 TO n - 1 DO ok := VG.Tell(ids[i], m) END;
			Drain;
			k := VG.Tick(acc, -1); k := VG.Tick(acc, -1); Drain
		END;
		a1 := Kernel.AllocCount();
		Line("VGrain allocs=", a1 - a0); Console.WriteLn;
		UnitAssert.True(acc.passivations >= 10 * n, "выгрузки были");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ноль выделений на 100 тысяч подъёмов и выгрузок")
	END TestProcNoAllocationsInSteadyState;

	PROCEDURE Collects (rounds: INTEGER): LONGINT;
		VAR t: LONGINT; i: INTEGER;
	BEGIN
		t := Kernel.Time();
		FOR i := 1 TO rounds DO Kernel.Collect END;
		RETURN Kernel.Time() - t
	END Collects;

	PROCEDURE TestProcCollectorDoesNotSeeVirtuals*;
	(* Пауза сборки при 10 тысячах и при миллионе поднятых виртуальных
	   акторов одна и та же. *)
		CONST small = 10000; big = 1000000;
		VAR rounds, i: INTEGER; tSmall, tBig, t: LONGINT; id: VG.Id; m: Add; ok: BOOLEAN;
	BEGIN
		m.x := 1;
		FOR i := 1 TO small DO VG.IdOf(nj, 100000000 + i, id); ok := VG.Tell(id, m) END;
		Drain; Kernel.Collect;
		rounds := 0; t := Kernel.Time();
		REPEAT Kernel.Collect; INC(rounds) UNTIL (rounds >= 2000) OR (rounds >= 5) & (Kernel.Time() - t >= 100);
		tSmall := Collects(rounds);
		FOR i := small + 1 TO big DO VG.IdOf(nj, 100000000 + i, id); ok := VG.Tell(id, m) END;
		Drain; Kernel.Collect;
		tBig := Collects(rounds);
		Line("VGrain gc rounds=", rounds); Line(" smallMs=", tSmall); Line(" bigMs=", tBig);
		Line(" active=", nj.active); Console.WriteLn;
		UnitAssert.True(nj.active >= big, "миллион поднят");
		UnitAssert.True(tBig <= 2 * tSmall + 50, "пауза сборки не растёт с числом виртуальных акторов")
	END TestProcCollectorDoesNotSeeVirtuals;

END Actor_devVGrain.
