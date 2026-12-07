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
	останавливает себя, RaftVNode.broken). Поток растёт без среза (журнал в памяти для модели; срез — не сделан).
	Горячий путь (Save) без выделений: события на стеке, кадр — в ActorVPersist.Append. *)

	IMPORT ActorJournal, VP := ActorVPersist, Core := RaftCore, RaftStorage;

	CONST
		dataCap* = 256;	(** наибольшее тело записи журнала, байт *)
		snapCap* = 3584;	(** наибольший снимок автомата, байт *)
		(** переключатели мутаций — только для тестов *)
		mutNoHard* = 0;	(** Save не сохраняет срок и голос: после подъёма узел голосует второй раз в том же сроке *)
		mutLeaderNoLog* = 1;	(** лидер не пишет свои новые записи (считает себя в большинстве без записи на носитель) *)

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
			log: Core.Entries	(* log[i] — запись i *)
		END;

	VAR
		mutations*: SET;
		saves-, events-: INTEGER;	(** удачных Save; событий записано всеми хранилищами *)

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

	PROCEDURE (s: Store) Compact* (index, term: INTEGER; snap: Core.Bytes; voters, learners: SET; OUT res: INTEGER);
	BEGIN
		res := RaftStorage.ok; PutSnap(s, index, term, snap, voters, learners, res)
	END Compact;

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

	PROCEDURE (s: Store) Load* (OUT term, vote, commit, snapIndex, snapTerm: INTEGER; OUT snap: Core.Bytes;
		OUT log: Core.Entries; OUT last, res: INTEGER; OUT voters, learners: SET; OUT hasConf: BOOLEAN);
		VAR l: Loader; seq: LONGINT; k, r: INTEGER;
	BEGIN
		NEW(l); l.vote := Core.none; NEW(l.log, 16);
		VP.Read(s.j, s.stream, 1, l, seq, r);
		term := l.term; vote := l.vote; commit := l.commit;
		snapIndex := l.snapIndex; snapTerm := l.snapTerm; snap := l.snap;
		voters := l.voters; learners := l.learners; hasConf := l.hasConf;
		last := l.last; IF last < snapIndex THEN last := snapIndex END;
		IF commit < snapIndex THEN commit := snapIndex END;
		IF r # ActorJournal.ok THEN res := RaftStorage.failed; log := NIL; RETURN END;
		Grow(l, last);
		NEW(log, last - snapIndex + 1);
		FOR k := snapIndex + 1 TO last DO log[k - snapIndex] := l.log[k] END;
		res := RaftStorage.ok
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
