MODULE Actor_devVNetTcp;
(** Провод ActorVNetTcp внутри одного процесса: два провода на 127.0.0.1, рукопожатие, кадр доходит до Deliver,
	обрыв замечается. Сокеты — через Os (ADR 0093), поэтому тот же тест идёт на Linux и на Windows (wine), ADR 0085. *)

	IMPORT ActorVNet, ActorVNetTcp, UnitAssert;

	VAR wa, wb: ActorVNetTcp.Wire;

	PROCEDURE Adr (x: INTEGER; OUT adr: ARRAY OF CHAR);
		VAR i, j: INTEGER; t: ARRAY 12 OF CHAR;
	BEGIN
		adr := "127.0.0.1:"; j := 10;
		i := 0; REPEAT t[i] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(i) UNTIL x = 0;
		WHILE i > 0 DO DEC(i); adr[j] := t[i]; INC(j) END; adr[j] := 0X
	END Adr;

	PROCEDURE Open (OUT w: ActorVNetTcp.Wire; OUT adr: ARRAY OF CHAR);
		VAR port, res: INTEGER;
	BEGIN
		port := 38500; res := 3; w := NIL;
		WHILE (res = 3) & (port < 38600) DO
			Adr(port, adr);
			ActorVNetTcp.New(adr, w, res);
			IF res = 3 THEN INC(port) END
		END;
		UnitAssert.EqualInt(0, res, "провод слушает")
	END Open;

	PROCEDURE PollBoth (rounds: INTEGER);
		VAR i, r: INTEGER;
	BEGIN
		FOR i := 1 TO rounds DO r := ActorVNetTcp.Poll(wa, 5); r := ActorVNetTcp.Poll(wb, 5) END
	END PollBoth;

	PROCEDURE TestProcFrameCrossesLoopback*;
		VAR aa, ab: ARRAY 32 OF CHAR; f: ARRAY 16 OF BYTE; i: INTEGER; before: LONGINT;
	BEGIN
		Open(wa, aa); Open(wb, ab);
		ActorVNet.Join("a", wa);
		ActorVNetTcp.Peer(wa, "b", ab);
		UnitAssert.True(~wa.Send("c", f, 8), "неизвестному узлу — отказ");
		FOR i := 0 TO 15 DO f[i] := 0 END;
		before := ActorVNet.dropped;
		UnitAssert.True(wa.Send("b", f, 8), "кадр принят в буфер");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(wb.accepted), "соединение принято");
		UnitAssert.EqualInt(0, SHORT(wb.refused), "рукопожатие не отвергнуто");
		UnitAssert.EqualInt(0, ActorVNetTcp.Pending(wa), "исходящее ушло");
		UnitAssert.EqualInt(1, SHORT(ActorVNet.dropped - before), "кадр дошёл до Deliver (короткий — учтён как потерянный)");
		ActorVNetTcp.Shutdown(wa); ActorVNetTcp.Shutdown(wb);
		ActorVNet.Leave
	END TestProcFrameCrossesLoopback;

	PROCEDURE TestProcPeerCloseIsNoticed*;
		VAR aa, ab: ARRAY 32 OF CHAR; f: ARRAY 16 OF BYTE; i: INTEGER;
	BEGIN
		Open(wa, aa); Open(wb, ab);
		ActorVNet.Join("a", wa);
		ActorVNetTcp.Peer(wa, "b", ab);
		FOR i := 0 TO 15 DO f[i] := 0 END;
		UnitAssert.True(wa.Send("b", f, 8), "кадр принят в буфер");
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(wb.accepted), "соединение принято");
		ActorVNetTcp.Shutdown(wa);
		PollBoth(20);
		UnitAssert.EqualInt(1, SHORT(wb.lost), "обрыв замечен");
		ActorVNetTcp.Shutdown(wb);
		ActorVNet.Leave
	END TestProcPeerCloseIsNoticed;

END Actor_devVNetTcp.
