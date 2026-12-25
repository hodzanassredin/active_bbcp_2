MODULE Raft_devCore;
(** Сценарные проверки автомата RaftCore на ручном пуле писем.

	TestCommitNeverDecreases: три узла, пачка в одну запись, запоздалый
	отказ и потерянные подтверждения. Лидер повторно шлёт раннюю пачку
	(prev = 0) с leaderCommit 4, у последователя commit уже 3; прежде
	HandleAppend ставил commit := MIN(leaderCommit, prev + cnt) = 1, и
	commit убывал (после рестарта — откат к старой конфигурации). *)

	IMPORT Log, Core := RaftCore, UnitAssert;

	CONST A = 0; B = 1; C = 2; maxPool = 256;

	VAR
		nd: ARRAY 3 OF Core.Node;
		pool: ARRAY maxPool OF Core.Msg; np, step: INTEGER;

	PROCEDURE Flush (i: INTEGER);
		VAR r: Core.Ready; m, nx: Core.Msg;
	BEGIN
		WHILE Core.HasReady(nd[i]) DO
			Core.GetReady(nd[i], r); m := r.msgs;
			WHILE m # NIL DO nx := m.next; m.next := NIL; pool[np] := m; INC(np); m := nx END;
			Core.Advance(nd[i], r)
		END
	END Flush;

	PROCEDURE Take (kind, to, index: INTEGER; ok: BOOLEAN): Core.Msg;
	(* first pooled message of this kind to node to; index < 0 — any; for appendResp ok is checked *)
		VAR k, j: INTEGER; m: Core.Msg;
	BEGIN
		k := 0;
		WHILE (k < np) & ~((pool[k].kind = kind) & (pool[k].to = to)
				& ((index < 0) OR (pool[k].index = index))
				& ((kind # Core.appendResp) OR (pool[k].ok = ok))) DO INC(k) END;
		IF k = np THEN RETURN NIL END;
		m := pool[k]; FOR j := k TO np - 2 DO pool[j] := pool[j + 1] END; DEC(np);
		RETURN m
	END Take;

	PROCEDURE Deliver (m: Core.Msg);
	BEGIN
		UnitAssert.True(m # NIL, "письмо есть в пуле"); IF m = NIL THEN RETURN END;
		Core.Step(nd[m.to], m); Flush(m.to)
	END Deliver;

	PROCEDURE DropTo (to: INTEGER);
		VAR k, j: INTEGER;
	BEGIN
		k := 0;
		WHILE k < np DO
			IF pool[k].to = to THEN FOR j := k TO np - 2 DO pool[j] := pool[j + 1] END; DEC(np) ELSE INC(k) END
		END
	END DropTo;

	PROCEDURE Ack (from, kind: INTEGER);
	(* deliver every pooled message kind -> from, then its replies -> A *)
		VAR m: Core.Msg;
	BEGIN
		m := Take(kind, from, -1, TRUE);
		WHILE m # NIL DO Deliver(m); m := Take(kind, from, -1, TRUE) END
	END Ack;

	PROCEDURE Show;
		VAR i: INTEGER;
	BEGIN
		Log.String("step "); Log.Int(step);
		FOR i := 0 TO 2 DO Log.String(" | role"); Log.Int(nd[i].role); Log.String(" last"); Log.Int(nd[i].last); Log.String(" commit"); Log.Int(nd[i].commit) END;
		Log.String(" | np"); Log.Int(np); Log.Ln
	END Show;

	PROCEDURE TestCommitNeverDecreases*;
		VAR i, idx: INTEGER; m, rej, dup: Core.Msg; c3: INTEGER;
	BEGIN
		np := 0;
		FOR i := 0 TO 2 DO
			nd[i] := Core.New(i, 3, 1, 10, 0, Core.none, 0, 0, NIL, NIL, 0);
			Core.SetFeatures(nd[i], FALSE, FALSE); Core.SetBatch(nd[i], 1)
		END;
		step := 1; (* 1. A campaigns in term 1, B and C vote *)
		WHILE nd[A].role # Core.candidate DO Core.Tick(nd[A]) END;
		Flush(A);
		Deliver(Take(Core.voteReq, B, -1, FALSE)); Deliver(Take(Core.voteReq, C, -1, FALSE));
		Deliver(Take(Core.voteResp, A, -1, FALSE)); Flush(A);
		m := Take(Core.voteResp, A, -1, FALSE); IF m # NIL THEN Deliver(m) END;
		UnitAssert.True(nd[A].role = Core.leader, "A leads");
		Show; step := 2; (* 2. two commands: batches prev=0,1,2 to B and C *)
		idx := Core.Propose(nd[A], NIL); Flush(A);
		idx := Core.Propose(nd[A], NIL); Flush(A);
		Show; step := 3; (* 3. B gets prev=1 first (reordered): reject with hint 0, kept in flight *)
		dup := Take(Core.appendReq, B, 1, FALSE); Deliver(dup);
		rej := Take(Core.appendResp, A, -1, FALSE);
		UnitAssert.True((rej # NIL) & ~rej.ok, "B rejects the reordered batch");
		Deliver(Take(Core.appendReq, B, 0, FALSE)); Deliver(dup);	(* duplicate *)
		Deliver(Take(Core.appendReq, B, 2, FALSE));
		DropTo(A);	(* B's acks are lost *)
		Show; step := 4; (* 4. C acks everything: A commits 3 *)
		Ack(C, Core.appendReq); Ack(A, Core.appendResp); DropTo(C);
		UnitAssert.EqualInt(3, nd[A].commit, "A commits 3 with C");
		Show; step := 5; (* 5. heartbeat to B carries commit 3 *)
		DropTo(B); Core.Tick(nd[A]); Flush(A);
		Deliver(Take(Core.appendReq, B, -1, FALSE)); DropTo(A);
		c3 := nd[B].commit;
		UnitAssert.EqualInt(3, c3, "B learns commit 3");
		Show; step := 6; (* 6. a fourth command commits with C *)
		DropTo(B); DropTo(C);
		idx := Core.Propose(nd[A], NIL); Flush(A); DropTo(B);
		Ack(C, Core.appendReq); Ack(A, Core.appendResp); DropTo(B); DropTo(C);
		UnitAssert.EqualInt(4, nd[A].commit, "A commits 4");
		Show; step := 7; (* 7. the delayed reject arrives: A resends prev=0 with leaderCommit 4 *)
		Deliver(rej);
		m := Take(Core.appendReq, B, -1, FALSE);
		UnitAssert.True((m # NIL) & (m.index = 0) & (m.commit = 4), "A resends the first batch");
		Show; step := 8; (* 8. B: commit := min(4, 1) *)
		Deliver(m);
		Show; Log.String("B commit before "); Log.Int(c3); Log.String(", after "); Log.Int(nd[B].commit); Log.Ln;
		UnitAssert.True(nd[B].commit >= c3, "follower commit never decreases")
	END TestCommitNeverDecreases;

END Raft_devCore.
