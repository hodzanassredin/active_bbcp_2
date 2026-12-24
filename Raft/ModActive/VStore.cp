MODULE RaftVStore;
(** Стойкое состояние узла Raft (RaftStorage) в потоке журнала ActorJournal событиями ActorVPersist (ADR 0141).

	Узел RaftVNode переживает перезапуск, если хранилище отдаёт после Load то, что сохранили последние удачные Save и
	Compact. Здесь это поток событий: каждое — запись без указателей (расширение ActorVPersist.Event), кадр пишет
	ActorVPersist.Append; Load читает поток с начала (ActorVPersist.Read) и собирает срок, голос, снимок и журнал.
	Журнал (ActorJournal.Journal) — общий для всех узлов и живёт дольше воплощений узла: падение узла — его Stop, подъём —
	новый Start с новым хранилищем New(j, тот же поток), то есть с тем, что «на диске».

	События одной Save по порядку: Snap (снимок от лидера), Hard (срок и голос), Ent (записи r.from .. r.last), Mark
	(журнал кончается на r.last, отброшен хвост после него; известный commit). Compact — событие Snap. Порядок внутри
	одного Save безразличен для Load: Load применяет их по очереди, а Mark режет хвост, записанный прошлыми Save.

	Пределы: тело записи журнала — до dataCap байт, снимок автомата — до snapCap байт; больше — res = failed (узел
	останавливает себя, RaftVNode.broken). Горячий путь (Save) без выделений: события на стеке, кадр — в ActorVPersist.Append.

	Срез потока по снимку (ADR 0193). После события Snap Compact собирает состояние так же, как Load, и сохраняет его снимком
	журнала (ActorJournal.SaveSnapshot после последнего события потока): срок, голос, commit, длина журнала, снимок
	автомата, состав и записи после снимка автомата. Load берёт снимок журнала (LoadSnapshot) и читает только события
	после него; поток без снимка читается с начала, как раньше. Сбор и кадр среза выделяют память — это Compact, не Save.
	Удалить старые события с носителя — дело журнала (у ActorJournal такого вызова нет): здесь их перестают читать. *)

	IMPORT S := SYSTEM, ActorJournal, VP := ActorVPersist, Core := RaftCore, RaftStorage;

	CONST
		dataCap* = 256;	(** наибольшее тело записи журнала, байт *)
		snapCap* = 3584;	(** наибольший снимок автомата, байт *)
		(** переключатели мутаций — только для тестов *)
		mutNoHard* = 0;	(** Save не сохраняет срок и голос: после подъёма узел голосует второй раз в том же сроке *)
		mutLeaderNoLog* = 1;	(** лидер не пишет свои новые записи (считает себя в большинстве без записи на носитель) *)
		mutCutNoTail* = 2;	(** срез теряет записи журнала после снимка автомата *)
		mutCutSkip* = 3;	(** Load после среза пропускает первое событие за ним *)
		mutNoCut* = 4;	(** Compact не срезает поток: Load читает с начала *)
		cutMagic = 52565331H;	(* "RVS1" *)

	TYPE
		Store = POINTER TO RECORD (RaftStorage.Storage)
			j: ActorJournal.Journal;
			stream: ARRAY 64 OF CHAR
		END;

		Hard = RECORD (VP.Event) term, vote: INTEGER END;
		Ent = RECORD (VP.Event)
			index, term, kind, node, len, pad: INTEGER;	(* len < 0 — тело NIL *)
			data: ARRAY dataCap OF BYTE
		END;
		Mark = RECORD (VP.Event) last, commit: INTEGER END;	(* last < 0 — длина журнала не менялась *)
		Snap = RECORD (VP.Event)
			index, term, len, pad: INTEGER;
			voters, learners: SET;
			data: ARRAY snapCap OF BYTE
		END;

		Loader = POINTER TO RECORD (VP.Visitor)
			term, vote, commit, last, snapIndex, snapTerm: INTEGER;
			snap: Core.Bytes;
			voters, learners: SET; hasConf: BOOLEAN;
			log: Core.Entries;	(* log[i] — запись i *)
			seen: INTEGER	(* событий прочитано *)
		END;

	VAR
		mutations*: SET;
		saves-, events-: INTEGER;	(** удачных Save; событий записано всеми хранилищами *)
		cuts-: INTEGER;	(** срезов потока (снимков журнала) *)
		loadEvents-: INTEGER;	(** событий прочитано последним Load (после среза — только хвост) *)

	PROCEDURE (IN e: Ent) Used* (): INTEGER;
	BEGIN IF e.len > 0 THEN RETURN 24 + e.len ELSE RETURN 24 END END Used;

	PROCEDURE (IN e: Snap) Used* (): INTEGER;
	BEGIN IF e.len > 0 THEN RETURN 24 + e.len ELSE RETURN 24 END END Used;

	PROCEDURE Put (s: Store; IN e: VP.Event; VAR res: INTEGER);
		VAR r: INTEGER;
	BEGIN
		IF res # RaftStorage.ok THEN RETURN END;
		VP.Append(s.j, s.stream, e, "raft", r);
		IF r = ActorJournal.ok THEN INC(events) ELSE res := RaftStorage.failed END
	END Put;

	PROCEDURE PutSnap (s: Store; index, term: INTEGER; b: Core.Bytes; voters, learners: SET; VAR res: INTEGER);
		VAR e: Snap; k: INTEGER;
	BEGIN
		e.index := index; e.term := term; e.voters := voters; e.learners := learners;
		IF b = NIL THEN e.len := -1
		ELSIF LEN(b^) > snapCap THEN res := RaftStorage.failed; RETURN
		ELSE e.len := LEN(b^); FOR k := 0 TO e.len - 1 DO e.data[k] := b[k] END
		END;
		Put(s, e, res)
	END PutSnap;

	PROCEDURE (s: Store) Save* (nd: Core.Node; IN r: Core.Ready; OUT res: INTEGER);
		VAR h: Hard; e: Ent; m: Mark; x: Core.Entry; i, k: INTEGER;
	BEGIN
		res := RaftStorage.ok;
		IF r.snap # NIL THEN PutSnap(s, r.snapIndex, r.snapTerm, r.snap, nd.snapVoters, nd.snapLearners, res) END;
		IF r.hard & ~(mutNoHard IN mutations) THEN h.term := r.term; h.vote := r.vote; Put(s, h, res) END;
		m.last := -1;
		IF (mutLeaderNoLog IN mutations) & (nd.role = Core.leader) & (r.from <= r.last) THEN m.last := r.from - 1
		ELSIF r.from <= r.last + 1 THEN
			FOR i := r.from TO r.last DO
				Core.EntryAt(nd, i, x);
				e.index := i; e.term := x.term; e.kind := x.kind; e.node := x.node;
				IF x.data = NIL THEN e.len := -1
				ELSIF LEN(x.data^) > dataCap THEN res := RaftStorage.failed; RETURN
				ELSE e.len := LEN(x.data^); FOR k := 0 TO e.len - 1 DO e.data[k] := x.data[k] END
				END;
				Put(s, e, res)
			END;
			m.last := r.last
		END;
		m.commit := nd.commit; Put(s, m, res);
		IF res = RaftStorage.ok THEN INC(saves) END
	END Save;

	PROCEDURE Grow (l: Loader; i: INTEGER);
		VAR a: Core.Entries; k: INTEGER;
	BEGIN
		IF i >= LEN(l.log^) THEN
			NEW(a, 2 * i + 16); FOR k := 0 TO LEN(l.log^) - 1 DO a[k] := l.log[k] END; l.log := a
		END
	END Grow;

	PROCEDURE (l: Loader) Visit (IN e: VP.Event; IN m: ActorJournal.Meta);
		VAR k: INTEGER;
	BEGIN
		INC(l.seen);
		WITH e: Hard DO l.term := e.term; l.vote := e.vote
		| e: Ent DO
			Grow(l, e.index);
			l.log[e.index].term := e.term; l.log[e.index].kind := e.kind; l.log[e.index].node := e.node;
			IF e.len < 0 THEN l.log[e.index].data := NIL
			ELSE NEW(l.log[e.index].data, e.len); FOR k := 0 TO e.len - 1 DO l.log[e.index].data[k] := e.data[k] END
			END
		| e: Mark DO
			IF e.last >= 0 THEN l.last := e.last END;
			IF e.commit > l.commit THEN l.commit := e.commit END
		| e: Snap DO
			IF e.index > l.snapIndex THEN
				l.snapIndex := e.index; l.snapTerm := e.term; l.voters := e.voters; l.learners := e.learners; l.hasConf := TRUE;
				IF e.len < 0 THEN l.snap := NIL
				ELSE NEW(l.snap, e.len); FOR k := 0 TO e.len - 1 DO l.snap[k] := e.data[k] END
				END
			END
		ELSE
		END
	END Visit;

	(* --- срез: состояние кадром снимка журнала --------------------------------------- *)

	PROCEDURE PutInt (b: Core.Bytes; VAR at: INTEGER; x: INTEGER);
	BEGIN S.PUT(S.ADR(b[at]), x); INC(at, 4) END PutInt;

	PROCEDURE GetInt (b: ActorJournal.Bytes; VAR at: INTEGER; len: INTEGER; VAR ok: BOOLEAN): INTEGER;
		VAR x: INTEGER;
	BEGIN
		IF ~ok OR (at + 4 > len) THEN ok := FALSE; RETURN 0 END;
		S.GET(S.ADR(b[at]), x); INC(at, 4); RETURN x
	END GetInt;

	PROCEDURE PutData (b: Core.Bytes; VAR at: INTEGER; d: Core.Bytes);
		VAR k: INTEGER;
	BEGIN
		IF d = NIL THEN PutInt(b, at, -1)
		ELSE PutInt(b, at, LEN(d^)); FOR k := 0 TO LEN(d^) - 1 DO b[at + k] := d[k] END; INC(at, (LEN(d^) + 3) DIV 4 * 4)
		END
	END PutData;

	PROCEDURE GetData (b: ActorJournal.Bytes; VAR at: INTEGER; len: INTEGER; VAR ok: BOOLEAN): Core.Bytes;
		VAR n, k: INTEGER; d: Core.Bytes;
	BEGIN
		n := GetInt(b, at, len, ok);
		IF ~ok OR (n < 0) THEN RETURN NIL END;
		IF n > len - at THEN ok := FALSE; RETURN NIL END;	(* не at + n > len: перенос через MAX(INTEGER) *)
		NEW(d, n); FOR k := 0 TO n - 1 DO d[k] := b[at + k] END; INC(at, (n + 3) DIV 4 * 4);
		RETURN d
	END GetData;

	PROCEDURE DataSize (d: Core.Bytes): INTEGER;
	BEGIN IF d = NIL THEN RETURN 4 ELSE RETURN 4 + (LEN(d^) + 3) DIV 4 * 4 END END DataSize;

	PROCEDURE Norm (l: Loader);
	BEGIN
		IF l.last < l.snapIndex THEN l.last := l.snapIndex END;
		IF l.commit < l.snapIndex THEN l.commit := l.snapIndex END;
		Grow(l, l.last)
	END Norm;

	PROCEDURE Decode (l: Loader; b: ActorJournal.Bytes; len: INTEGER): BOOLEAN;
	(* кадр среза -> l; FALSE — кадр испорчен *)
		VAR at, i, from: INTEGER; ok: BOOLEAN;
	BEGIN
		ok := TRUE; at := 0;
		IF GetInt(b, at, len, ok) # cutMagic THEN RETURN FALSE END;
		l.term := GetInt(b, at, len, ok); l.vote := GetInt(b, at, len, ok); l.commit := GetInt(b, at, len, ok);
		l.last := GetInt(b, at, len, ok); l.snapIndex := GetInt(b, at, len, ok); l.snapTerm := GetInt(b, at, len, ok);
		l.voters := BITS(GetInt(b, at, len, ok)); l.learners := BITS(GetInt(b, at, len, ok));
		l.hasConf := GetInt(b, at, len, ok) # 0;
		l.snap := GetData(b, at, len, ok);
		from := GetInt(b, at, len, ok);
		IF ~ok OR (l.snapIndex < 0) OR (l.last < l.snapIndex) OR (from < l.snapIndex) OR (from - 1 > l.last)
			OR (l.last > MAX(INTEGER) DIV 2 - 16) THEN RETURN FALSE END;	(* Grow: 2 * i + 16 без переноса *)
		(* запись хвоста — не меньше 16 байт: иначе Grow(l, l.last) выделил бы массив под чужое l.last *)
		IF (l.last - from + 1) > (len - at) DIV 16 THEN RETURN FALSE END;
		Grow(l, l.last);
		FOR i := from TO l.last DO
			l.log[i].term := GetInt(b, at, len, ok); l.log[i].kind := GetInt(b, at, len, ok);
			l.log[i].node := GetInt(b, at, len, ok); l.log[i].data := GetData(b, at, len, ok)
		END;
		RETURN ok
	END Decode;

	PROCEDURE Gather (s: Store; l: Loader; OUT res: INTEGER);
	(* l — состояние потока: снимок журнала (если есть) и события после него *)
		VAR seq: LONGINT; data: ActorJournal.Bytes; len, r: INTEGER;
	BEGIN
		l.vote := Core.none; NEW(l.log, 16);
		s.j.LoadSnapshot(s.stream, seq, data, len, r);
		IF r = ActorJournal.ok THEN
			IF ~Decode(l, data, len) THEN res := RaftStorage.failed; RETURN END;
			IF mutCutSkip IN mutations THEN INC(seq) END
		ELSIF r = ActorJournal.absent THEN seq := 0
		ELSE res := RaftStorage.failed; RETURN
		END;
		VP.Read(s.j, s.stream, seq + 1, l, seq, r);
		IF r # ActorJournal.ok THEN res := RaftStorage.failed; RETURN END;
		Norm(l); res := RaftStorage.ok
	END Gather;

	PROCEDURE Cut (s: Store; OUT res: INTEGER);
	(* состояние потока — кадром снимка журнала после последнего события *)
		VAR l: Loader; b: Core.Bytes; at, size, i, from, r: INTEGER; seq: LONGINT;
	BEGIN
		NEW(l); Gather(s, l, res);
		IF res # RaftStorage.ok THEN RETURN END;
		from := l.snapIndex + 1; IF mutCutNoTail IN mutations THEN from := l.last + 1 END;
		size := 48 + DataSize(l.snap);
		FOR i := from TO l.last DO INC(size, 12 + DataSize(l.log[i].data)) END;
		NEW(b, size); at := 0;
		PutInt(b, at, cutMagic); PutInt(b, at, l.term); PutInt(b, at, l.vote); PutInt(b, at, l.commit);
		PutInt(b, at, l.last); PutInt(b, at, l.snapIndex); PutInt(b, at, l.snapTerm);
		PutInt(b, at, ORD(l.voters)); PutInt(b, at, ORD(l.learners));
		IF l.hasConf THEN PutInt(b, at, 1) ELSE PutInt(b, at, 0) END;
		PutData(b, at, l.snap); PutInt(b, at, from);
		FOR i := from TO l.last DO
			PutInt(b, at, l.log[i].term); PutInt(b, at, l.log[i].kind); PutInt(b, at, l.log[i].node); PutData(b, at, l.log[i].data)
		END;
		ASSERT(at <= size, 100);
		seq := s.j.Last(s.stream);
		IF seq <= 0 THEN RETURN END;
		s.j.SaveSnapshot(s.stream, seq, b^, at, r);
		IF r = ActorJournal.ok THEN INC(cuts) ELSE res := RaftStorage.failed END
	END Cut;

	PROCEDURE (s: Store) Compact* (index, term: INTEGER; snap: Core.Bytes; voters, learners: SET; OUT res: INTEGER);
	BEGIN
		res := RaftStorage.ok; PutSnap(s, index, term, snap, voters, learners, res);
		IF (res = RaftStorage.ok) & ~(mutNoCut IN mutations) THEN Cut(s, res) END
	END Compact;

	PROCEDURE (s: Store) Load* (OUT term, vote, commit, snapIndex, snapTerm: INTEGER; OUT snap: Core.Bytes;
		OUT log: Core.Entries; OUT last, res: INTEGER; OUT voters, learners: SET; OUT hasConf: BOOLEAN);
		VAR l: Loader; k: INTEGER;
	BEGIN
		NEW(l); Gather(s, l, res); loadEvents := l.seen;
		term := l.term; vote := l.vote; commit := l.commit;
		snapIndex := l.snapIndex; snapTerm := l.snapTerm; snap := l.snap;
		voters := l.voters; learners := l.learners; hasConf := l.hasConf;
		last := l.last;
		IF res # RaftStorage.ok THEN log := NIL; RETURN END;
		NEW(log, last - snapIndex + 1);
		FOR k := snapIndex + 1 TO last DO log[k - snapIndex] := l.log[k] END
	END Load;

	PROCEDURE New* (j: ActorJournal.Journal; IN stream: ARRAY OF CHAR): RaftStorage.Storage;
	(** Хранилище в потоке stream журнала j: пустой поток — срок 0, голоса нет, журнал пуст, состава нет.
		Пред: j # NIL — 20; stream # "" и короче 64 знаков — 21. *)
		VAR s: Store;
	BEGIN
		ASSERT(j # NIL, 20); ASSERT((stream # "") & (LEN(stream$) < 64), 21);
		NEW(s); s.j := j; s.stream := stream$;
		RETURN s
	END New;

END RaftVStore.
