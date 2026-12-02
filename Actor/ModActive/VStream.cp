MODULE ActorVStream;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Потоки как Orleans Streams на виртуальных акторах ActorVGrain
	(docs/vactors-plan.md, раздел 5а, П4; ADR 0056).

	Поток — виртуальный актор вида, зарегистрированного NewKind; адрес —
	VG.Id; StreamId(k, ns, key) даёт ключ из пространства и ключа строкой.
	Публикация — письмо потоку (Publish = VG.Tell); письмо — расширение
	Event. Поток раздаёт копию письма подписчикам (VG.Tell), поставив в неё
	свой адрес и номер позиции pos. Подписка — письмами Sub/Unsub по Id;
	первые inline подписчиков — в состоянии потока, остальные — страницами
	во внешнем хранилище вида (Store, записи "ActorVStream.subs.<страница>"
	по ключу потока).

	Два вида потока:
	- надёжный — вид с хранилищем при заданном журнале ActorVGrain (SetLog):
	  письма потока пишутся в журнал пачками. pos = номер записи журнала *
	  posBase + порядковый номер события потока в этой записи; после подъёма
	  (Recover) номера те же. Подписчик хранит последний pos (Cursor) и,
	  поднявшись, шлёт Sub с from = pos + 1: поток читает журнал с записи
	  from DIV posBase (ActorSeq.Journal) и несброшенную пачку
	  (ActorVGrain.ReadPending) и шлёт пропущенное, затем — новое. Повторы
	  отсекает Accept по pos. Догнать можно только то, что журнал ещё
	  хранит (до Trim после Checkpoint);
	- лёгкий — вид без хранилища: pos — счётчик, догоняния нет, выгрузка
	  забывает подписчиков.

	В кластере (ActorVNet) поток — обычный виртуальный актор: живёт у
	владельца корзины своего ключа, письма ему и от него идут кадрами.
	Догоняние читает журнал узла, где поток живёт сейчас.

	Небезопасный код (SYSTEM) — в этом модуле; модуль пользователя SYSTEM
	не импортирует. *)

	IMPORT S := SYSTEM, Kernel, ActorV, VG := ActorVGrain, Seq := ActorSeq;

	CONST
		ok* = 0;
		inline* = 8;	(** подписчиков в состоянии потока *)
		pageIds* = 63;	(** подписчиков на странице хранилища *)
		posBase* = 100000H;	(** pos = запись * posBase + номер в записи *)

		(** порчи — только для тестов (mutation) *)
		mutNoDedup* = 0;	(** Accept не отсекает повторы *)
		mutNoCatchUp* = 1;	(** Sub не догоняет журнал *)
		mutNoOverflow* = 2;	(** подписчик сверх inline теряется *)
		mutUnsubKeep* = 3;	(** Unsub не снимает подписчика *)
		mutPosCounter* = 4;	(** надёжный поток нумерует счётчиком, а не записью журнала *)
		mutReplayPos* = 5;	(** на проигрыше номер записи — как в работе (lastSeq + 1) *)
		mutNoPending* = 6;	(** догоняние не читает несброшенную пачку *)

		pageHead = 16;	(* ключ потока (8), номер страницы, число *)
		pageBytes = pageHead + pageIds * 16;

	TYPE
		(** Событие потока: расширение — запись без указателей. stream и pos
			ставит поток в копии для подписчика. *)
		Event* = ABSTRACT RECORD (ActorV.Msg)
			stream-: VG.Id;
			pos-: LONGINT
		END;

		(** Подписка who на поток; from > 0 — догнать события с pos >= from
			(надёжный поток). *)
		Sub* = RECORD (ActorV.Msg) who-: VG.Id; from-: LONGINT END;
		Unsub* = RECORD (ActorV.Msg) who-: VG.Id END;

		(** Позиция подписчика: в его состоянии. *)
		Cursor* = RECORD
			stream-: VG.Id;
			pos-, dups-: LONGINT	(** последний принятый; отброшено повторов *)
		END;

		(** Состояние потока: запись без указателей (снимок — копия байтов). *)
		State = RECORD (VG.State)
			batchNo, ord, last, published, caught: LONGINT;
			n, pages, over, pad: INTEGER;
			subs: ARRAY inline OF VG.Id
		END;

		PageBytes = POINTER [untagged] TO ARRAY pageBytes OF BYTE;
		EventP = POINTER [untagged] TO Event;

		Peek = RECORD (ActorV.Visitor) subs, last, published: LONGINT END;

		Page = RECORD
			key: LONGINT; page, n: INTEGER;
			ids: ARRAY pageIds OF VG.Id
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)
		fanned-, caughtUp-, refusedSubs-, pageFailures-: LONGINT;	(** копий разослано; догнано событий; подписок отвергнуто (нет места); отказов хранилища *)

		sample: State; noTemp: VG.NoTemp;
		eventTag, subTag, unsubTag: Kernel.Type;
		scr: ARRAY ActorV.maxMsg OF BYTE;	(* копия события для подписчиков *)
		pg: Page;
		jlog, jpend: Seq.Journal; jseq: Seq.Seq; letter: Seq.Letter;

	(* --- помощники ------------------------------------------------------------------------ *)

	PROCEDURE IsEvent (t: Kernel.Type): BOOLEAN;
		VAR lev: INTEGER;
	BEGIN
		lev := Kernel.LevelOf(eventTag);
		RETURN (t # NIL) & (Kernel.LevelOf(t) > lev) & (t.base[lev] = eventTag)
	END IsEvent;

	PROCEDURE FindType (IN full: ARRAY OF CHAR): Kernel.Type;
	(* "Модуль.Тип" -> описатель события или NIL *)
		VAR mn, tn: Kernel.Name; i, j, dot: INTEGER; m: Kernel.Module; t: Kernel.Type;
	BEGIN
		dot := -1; i := 0; WHILE (i < LEN(full)) & (full[i] # 0X) DO IF full[i] = "." THEN dot := i END; INC(i) END;
		IF (dot <= 0) OR (dot >= LEN(mn)) OR (i - dot >= LEN(tn)) THEN RETURN NIL END;
		FOR j := 0 TO dot - 1 DO mn[j] := full[j] END; mn[dot] := 0X;
		j := 0; i := dot + 1; WHILE full[i] # 0X DO tn[j] := full[i]; INC(i); INC(j) END; tn[j] := 0X;
		m := Kernel.ThisMod(mn); IF m = NIL THEN RETURN NIL END;
		t := Kernel.ThisType(m, tn);
		IF ~IsEvent(t) OR (t.size > ActorV.maxMsg) THEN RETURN NIL END;
		RETURN t
	END FindType;

	PROCEDURE PageNo (k: VG.Kind; page: INTEGER): INTEGER;
	(* номер записи хранилища для страницы page: своё имя на страницу, ключ —
	   ключ потока (без арифметики над ключом: на i386 переполнение LONGINT — трап) *)
		VAR name: ARRAY 40 OF CHAR; i, d: INTEGER;
	BEGIN
		name := "ActorVStream.subs."; i := 18; d := 1;
		WHILE page DIV d >= 10 DO d := d * 10 END;
		WHILE d > 0 DO name[i] := CHR(ORD("0") + page DIV d MOD 10); INC(i); d := d DIV 10 END;
		name[i] := 0X;
		RETURN k.store.TypeNo(name)
	END PageNo;

	PROCEDURE GetPage (k: VG.Kind; key: LONGINT; p: INTEGER): BOOLEAN;
		VAR len: INTEGER; b: PageBytes;
	BEGIN
		b := S.VAL(PageBytes, S.ADR(pg));
		IF ~k.store.Get(PageNo(k, p), key, b^, len) OR (len # pageBytes) OR (pg.key # key) OR (pg.page # p) THEN
			pg.key := key; pg.page := p; pg.n := 0; RETURN FALSE
		END;
		RETURN TRUE
	END GetPage;

	PROCEDURE PutPage (k: VG.Kind): BOOLEAN;
		VAR b: PageBytes;
	BEGIN
		b := S.VAL(PageBytes, S.ADR(pg));
		IF k.store.Put(PageNo(k, pg.page), pg.key, b^, pageBytes) THEN RETURN TRUE END;
		INC(pageFailures); RETURN FALSE
	END PutPage;

	PROCEDURE SameId (IN a, b: VG.Id): BOOLEAN;
	BEGIN
		RETURN (a.kind = b.kind) & (a.key = b.key)
	END SameId;

	PROCEDURE SendCopy (IN to: VG.Id; t: Kernel.Type);
		VAR okt: BOOLEAN;
	BEGIN
		okt := VG.Tell(to, S.THISRECORD(S.ADR(scr[0]), S.VAL(S.ADDRESS, t))); INC(fanned)
	END SendCopy;

	PROCEDURE Stamp (IN self: VG.Id; pos: LONGINT);
		VAR e: EventP;
	BEGIN
		e := S.VAL(EventP, S.ADR(scr[0]));
		e.stream := self; e.pos := pos
	END Stamp;

	(* --- обработчик потока ---------------------------------------------------------------- *)

	PROCEDURE Has (VAR s: State; k: VG.Kind; IN self, who: VG.Id): BOOLEAN;
		VAR i, p: INTEGER;
	BEGIN
		FOR i := 0 TO s.n - 1 DO IF SameId(s.subs[i], who) THEN RETURN TRUE END END;
		FOR p := 0 TO s.pages - 1 DO
			IF GetPage(k, self.key, p) THEN
				FOR i := 0 TO pg.n - 1 DO IF SameId(pg.ids[i], who) THEN RETURN TRUE END END
			END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE AddSub (VAR s: State; k: VG.Kind; IN self, who: VG.Id);
		VAR p: INTEGER;
	BEGIN
		IF Has(s, k, self, who) THEN RETURN END;
		IF s.n < inline THEN s.subs[s.n] := who; INC(s.n); RETURN END;
		IF (k.store = NIL) OR (mutNoOverflow IN mutations) THEN INC(refusedSubs); RETURN END;
		p := 0;
		WHILE (p < s.pages) & GetPage(k, self.key, p) & (pg.n = pageIds) DO INC(p) END;
		IF p = s.pages THEN pg.key := self.key; pg.page := p; pg.n := 0 END;
		pg.ids[pg.n] := who; INC(pg.n);
		IF PutPage(k) THEN
			IF p = s.pages THEN INC(s.pages) END;
			INC(s.over)
		END
	END AddSub;

	PROCEDURE DropSub (VAR s: State; k: VG.Kind; IN self, who: VG.Id);
		VAR i, p: INTEGER;
	BEGIN
		IF mutUnsubKeep IN mutations THEN RETURN END;
		FOR i := 0 TO s.n - 1 DO
			IF SameId(s.subs[i], who) THEN s.subs[i] := s.subs[s.n - 1]; DEC(s.n); RETURN END
		END;
		FOR p := 0 TO s.pages - 1 DO
			IF GetPage(k, self.key, p) THEN
				FOR i := 0 TO pg.n - 1 DO
					IF SameId(pg.ids[i], who) THEN
						pg.ids[i] := pg.ids[pg.n - 1]; DEC(pg.n);
						IF PutPage(k) THEN DEC(s.over) END;
						RETURN
					END
				END
			END
		END
	END DropSub;

	PROCEDURE FanOut (VAR s: State; k: VG.Kind; IN self: VG.Id; t: Kernel.Type);
		VAR i, p: INTEGER;
	BEGIN
		FOR i := 0 TO s.n - 1 DO SendCopy(s.subs[i], t) END;
		FOR p := 0 TO s.pages - 1 DO
			IF GetPage(k, self.key, p) THEN
				FOR i := 0 TO pg.n - 1 DO SendCopy(pg.ids[i], t) END
			END
		END
	END FanOut;

	PROCEDURE Reliable (k: VG.Kind): BOOLEAN;
	BEGIN
		RETURN (k.store # NIL) & ~k.noJournal & (VG.log # NIL)
	END Reliable;

	PROCEDURE CatchUp (k: VG.Kind; IN self, who: VG.Id; from: LONGINT);
	(* события потока с pos >= from из журнала и несброшенной пачки — who *)
		VAR cur, ord, pos: LONGINT; t: Kernel.Type; i: INTEGER; z: BYTE;
	BEGIN
		Seq.FromLog(jlog, VG.log, from DIV posBase - 1); Seq.From(jseq, jlog, letter);
		IF ~(mutNoPending IN mutations) THEN Seq.FromPending(jpend); Seq.Concat(jseq, jpend) END;
		cur := -1; ord := 0; z := 0;
		WHILE jseq.Next(letter) DO
			IF (letter.kind = k.id) & (letter.key = self.key) THEN
				t := FindType(letter.type);
				IF t # NIL THEN
					IF letter.seq # cur THEN cur := letter.seq; ord := 0 END;
					pos := cur * posBase + ord; INC(ord);
					IF pos >= from THEN
						FOR i := 0 TO t.size - 1 DO scr[i] := z END;
						IF letter.len > 0 THEN S.MOVE(S.ADR(letter.data[0]), S.ADR(scr[0]), MIN(letter.len, t.size)) END;
						Stamp(self, pos); SendCopy(who, t); INC(caughtUp)
					END
				END
			END
		END
	END CatchUp;

	PROCEDURE (VAR s: State) Handle (IN self: VG.Id; VAR tmp: VG.Temp; IN m: ActorV.Msg);
		VAR k: VG.Kind; t: Kernel.Type; b, pos: LONGINT;
	BEGIN
		k := VG.KindAt(self.kind);
		WITH m: Sub DO
			IF (m.from > 0) & Reliable(k) & ~(mutNoCatchUp IN mutations) & ~VG.Replaying() THEN CatchUp(k, self, m.who, m.from) END;
			AddSub(s, k, self, m.who)
		| m: Unsub DO DropSub(s, k, self, m.who)
		ELSE
			t := Kernel.TypeOf(m);
			IF IsEvent(t) THEN
				IF Reliable(k) & ~(mutPosCounter IN mutations) THEN
					IF VG.Replaying() & ~(mutReplayPos IN mutations) THEN b := VG.lastSeq ELSE b := VG.lastSeq + 1 END;
					IF b # s.batchNo THEN s.batchNo := b; s.ord := 0 END;
					pos := b * posBase + s.ord; INC(s.ord)
				ELSE pos := s.last + 1
				END;
				s.last := pos; INC(s.published);
				S.MOVE(S.ADR(m), S.ADR(scr[0]), t.size); Stamp(self, pos);
				FanOut(s, k, self, t)
			END
		END
	END Handle;

	PROCEDURE (VAR v: Peek) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: State DO v.subs := s.n + s.over; v.last := s.last; v.published := s.published END
	END Do;

	(* --- интерфейс ------------------------------------------------------------------------ *)

	PROCEDURE NewKind* (IN name: ARRAY OF CHAR; st: VG.Store; OUT k: VG.Kind; OUT res: INTEGER);
	(** Вид потоков name: st # NIL — надёжный (при журнале VG.SetLog), NIL —
		лёгкий. res — как у ActorVGrain.RegisterKind. *)
	BEGIN
		VG.RegisterKind(name, sample, noTemp, st, k, res)
	END NewKind;

	PROCEDURE StreamId* (k: VG.Kind; IN ns, key: ARRAY OF CHAR; OUT id: VG.Id);
	(** Адрес потока key в пространстве ns: ключ — ActorVGrain.KeyOf(ns + "/" + key). *)
		VAR s: ARRAY 256 OF CHAR; i, j: INTEGER;
	BEGIN
		i := 0; WHILE (i < LEN(ns)) & (ns[i] # 0X) & (i < 126) DO s[i] := ns[i]; INC(i) END;
		s[i] := "/"; INC(i);
		j := 0; WHILE (j < LEN(key)) & (key[j] # 0X) & (i < LEN(s) - 1) DO s[i] := key[j]; INC(i); INC(j) END;
		s[i] := 0X;
		VG.IdOf(k, VG.KeyOf(s), id)
	END StreamId;

	PROCEDURE Publish* (IN stream: VG.Id; IN e: Event): BOOLEAN;
	BEGIN
		RETURN VG.Tell(stream, e)
	END Publish;

	PROCEDURE Subscribe* (IN stream, who: VG.Id; from: LONGINT): BOOLEAN;
	(** who подписывается; from > 0 — догнать события с pos >= from. *)
		VAR m: Sub;
	BEGIN
		m.who := who; m.from := from;
		RETURN VG.Tell(stream, m)
	END Subscribe;

	PROCEDURE Unsubscribe* (IN stream, who: VG.Id): BOOLEAN;
		VAR m: Unsub;
	BEGIN
		m.who := who;
		RETURN VG.Tell(stream, m)
	END Unsubscribe;

	PROCEDURE Accept* (VAR c: Cursor; IN e: Event): BOOLEAN;
	(** В обработчике подписчика: TRUE — событие новое (pos больше
		последнего принятого этого потока), позиция сдвинута; FALSE — повтор. *)
	BEGIN
		IF (c.stream.kind = e.stream.kind) & (c.stream.key = e.stream.key) & (e.pos <= c.pos) & ~(mutNoDedup IN mutations) THEN
			INC(c.dups); RETURN FALSE
		END;
		c.stream := e.stream; c.pos := e.pos;
		RETURN TRUE
	END Accept;

	PROCEDURE Resume* (IN c: Cursor; IN stream, self: VG.Id): BOOLEAN;
	(** Подписчик self после подъёма: подписка с догонянием после c.pos. *)
	BEGIN
		RETURN Subscribe(stream, self, c.pos + 1)
	END Resume;

	PROCEDURE Info* (IN stream: VG.Id; OUT subs, last, published: LONGINT): BOOLEAN;
	(** Поднятый поток: подписчиков, последний pos, событий. FALSE — не поднят. *)
		VAR v: Peek;
	BEGIN
		IF ~VG.With(stream, v) THEN RETURN FALSE END;
		subs := v.subs; last := v.last; published := v.published;
		RETURN TRUE
	END Info;

	PROCEDURE InitMod;
		VAR e: Sub; u: Unsub;
	BEGIN
		subTag := Kernel.TypeOf(e); unsubTag := Kernel.TypeOf(u);
		eventTag := S.VAL(Kernel.Type, S.TYP(Event))
	END InitMod;

BEGIN
	InitMod
END ActorVStream.
