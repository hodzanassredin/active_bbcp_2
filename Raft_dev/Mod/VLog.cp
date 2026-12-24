MODULE Raft_devVLog;
(** Снимок автомата журнала пачек RaftVLog.Machine и сеансов RaftSm.Sessions: круговой путь Snapshot/Restore
	и отказ на испорченном или чужом снимке. Длина записи читается из снимка; проверка p + len > LEN(b)
	переносилась через MAX(INTEGER) — Restore выделял ~2 ГиБ и копировал SYSTEM.MOVE за конец снимка.
	Испорченный снимок обязан давать пустое состояние без трапа. TestProc… — в отдельном процессе:
	до правки процесс падает. *)

	IMPORT RaftSm, VL := RaftVLog, UnitAssert;

	CONST opFrag = 1; opCommit = 2; emptySnap = 20; snapVersion = 100000002;

	PROCEDURE Put (VAR b: ARRAY OF BYTE; VAR p: INTEGER; x: INTEGER);
		VAR k: INTEGER;
	BEGIN
		FOR k := 0 TO 3 DO b[p + k] := SHORT(SHORT(x MOD 256 - x MOD 256 DIV 128 * 256)); x := x DIV 256 END;
		INC(p, 4)
	END Put;

	PROCEDURE PutL (VAR b: ARRAY OF BYTE; VAR p: INTEGER; x: INTEGER);
	BEGIN
		Put(b, p, x); IF x < 0 THEN Put(b, p, -1) ELSE Put(b, p, 0) END
	END PutL;

	PROCEDURE Snap (IN b: ARRAY OF BYTE; len: INTEGER): RaftSm.Bytes;
		VAR r: RaftSm.Bytes; k: INTEGER;
	BEGIN
		NEW(r, len); FOR k := 0 TO len - 1 DO r[k] := b[k] END;
		RETURN r
	END Snap;

	PROCEDURE Cmd (m: VL.Machine; IN b: ARRAY OF BYTE; len: INTEGER);
		VAR r: RaftSm.Bytes;
	BEGIN
		r := m.Apply(1, b, 0, len)
	END Cmd;

	PROCEDURE Filled (): VL.Machine;
	(* две записи и недособранная пачка сеанса 7 *)
		VAR m: VL.Machine; b: ARRAY 64 OF BYTE; p: INTEGER;
	BEGIN
		m := VL.NewMachine()(VL.Machine);
		p := 0; Put(b, p, opFrag); Put(b, p, 5); Put(b, p, 0); Put(b, p, 01020304H); Cmd(m, b, p);
		p := 0; Put(b, p, opCommit); Put(b, p, 5); Put(b, p, 4); Cmd(m, b, p);
		p := 0; Put(b, p, opFrag); Put(b, p, 5); Put(b, p, 0); Put(b, p, 11H); Put(b, p, 22H); Cmd(m, b, p);
		p := 0; Put(b, p, opCommit); Put(b, p, 5); Put(b, p, 8); Cmd(m, b, p);
		p := 0; Put(b, p, opFrag); Put(b, p, 7); Put(b, p, 0); Put(b, p, 33H); Cmd(m, b, p);
		RETURN m
	END Filled;

	PROCEDURE Empty (m: VL.Machine; IN what: ARRAY OF CHAR);
	BEGIN
		UnitAssert.EqualInt(0, m.base, what + ": base");
		UnitAssert.EqualInt(0, m.last, what + ": last");
		UnitAssert.EqualInt(emptySnap, LEN(m.Snapshot()^), what + ": снимок пуст (нет записей и пачек)")
	END Empty;

	PROCEDURE TestRoundTrip*;
		VAR m, m2: VL.Machine; s, s2: RaftSm.Bytes; k: INTEGER;
	BEGIN
		m := Filled(); UnitAssert.EqualInt(2, m.last, "две записи");
		s := m.Snapshot();
		m2 := VL.NewMachine()(VL.Machine); m2.Restore(s);
		UnitAssert.EqualInt(2, m2.last, "Restore: две записи");
		s2 := m2.Snapshot();
		UnitAssert.EqualInt(LEN(s^), LEN(s2^), "Restore(Snapshot()): та же длина");
		k := 0; WHILE (k < LEN(s^)) & (s[k] = s2[k]) DO INC(k) END;
		UnitAssert.EqualInt(LEN(s^), k, "Restore(Snapshot()): те же байты")
	END TestRoundTrip;

	PROCEDURE TestShortRecord*;
	(* запись длиннее остатка снимка — без переноса *)
		VAR m: VL.Machine; b: ARRAY 64 OF BYTE; p: INTEGER;
	BEGIN
		p := 0; PutL(b, p, 0); Put(b, p, 1); Put(b, p, 0); Put(b, p, 100); Put(b, p, 0);
		m := Filled(); m.Restore(Snap(b, p)); Empty(m, "запись длиннее снимка")
	END TestShortRecord;

	PROCEDURE TestNegativeLen*;
		VAR m: VL.Machine; b: ARRAY 64 OF BYTE; p: INTEGER;
	BEGIN
		p := 0; PutL(b, p, 0); Put(b, p, 0); Put(b, p, 1); Put(b, p, 7); Put(b, p, -5); Put(b, p, 0);
		m := Filled(); m.Restore(Snap(b, p)); Empty(m, "пачка отрицательной длины")
	END TestNegativeLen;

	PROCEDURE TestProcHugeRecord*;
	(* base 0, одна запись длиной MAX(INTEGER) - 10: p + len переносится в отрицательное *)
		VAR m: VL.Machine; b: ARRAY 64 OF BYTE; p: INTEGER;
	BEGIN
		p := 0; PutL(b, p, 0); Put(b, p, 1); Put(b, p, 0); Put(b, p, MAX(INTEGER) - 10); Put(b, p, 0); Put(b, p, 0);
		m := Filled(); m.Restore(Snap(b, p)); Empty(m, "запись длиной MAX(INTEGER) - 10")
	END TestProcHugeRecord;

	PROCEDURE TestProcHugePending*;
	(* недособранная пачка длиной MAX(INTEGER) - 10 *)
		VAR m: VL.Machine; b: ARRAY 64 OF BYTE; p: INTEGER;
	BEGIN
		p := 0; PutL(b, p, 0); Put(b, p, 0); Put(b, p, 1); Put(b, p, 7); Put(b, p, MAX(INTEGER) - 10); Put(b, p, 0);
		m := Filled(); m.Restore(Snap(b, p)); Empty(m, "пачка длиной MAX(INTEGER) - 10")
	END TestProcHugePending;

	PROCEDURE TestProcSessionsHuge*;
	(* снимок сеансов: длина ответа сеанса и длина снимка автомата — MAX(INTEGER) - 10 *)
		VAR s: RaftSm.Sessions; m: VL.Machine; b: ARRAY 64 OF BYTE; p: INTEGER;
	BEGIN
		m := Filled(); s := RaftSm.New(m);
		p := 0; Put(b, p, snapVersion); Put(b, p, 1); Put(b, p, 3); Put(b, p, 1); Put(b, p, 1); Put(b, p, MAX(INTEGER) - 10);
		s.Restore(Snap(b, p)); Empty(m, "сеансы: ответ длиной MAX(INTEGER) - 10");
		m := Filled(); s := RaftSm.New(m);
		p := 0; Put(b, p, snapVersion); Put(b, p, 0); Put(b, p, MAX(INTEGER) - 10);
		s.Restore(Snap(b, p)); Empty(m, "сеансы: снимок автомата длиной MAX(INTEGER) - 10")
	END TestProcSessionsHuge;

	PROCEDURE TestSessionsRoundTrip*;
		VAR s, s2: RaftSm.Sessions; m, m2: VL.Machine;
	BEGIN
		m := Filled(); s := RaftSm.New(m);
		m2 := VL.NewMachine()(VL.Machine); s2 := RaftSm.New(m2);
		s2.Restore(s.Snapshot());
		UnitAssert.EqualInt(2, m2.last, "сеансы: снимок автомата восстановлен");
		UnitAssert.EqualInt(LEN(m.Snapshot()^), LEN(m2.Snapshot()^), "сеансы: тот же снимок автомата")
	END TestSessionsRoundTrip;

END Raft_devVLog.
