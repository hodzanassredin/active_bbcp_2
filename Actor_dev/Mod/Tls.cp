MODULE Actor_devTls;
(** Тесты списка допущенных узлов ActorNetTls.

	Отзывом считается уход узла, который был в прежнем списке; запись
	того же списка счётчик не двигает, а вернувшийся узел снова допущен
	(иначе закрытая когда-то связь не открылась бы никогда).
	TestReconnectReaders — настоящие рукопожатия на localhost с
	сертификатами Actor_devTlsData. TestPauseReportsLoss — кадр узлу в
	паузу после неудачного рукопожатия: наблюдатель обязан узнать о потере. *)

	IMPORT Services, AsyncIO, ActorCore, ActorNet, ActorNetTls, Actor_devTlsData, CommStreams, Strings, UnitAssert;

	CONST
		reconnects = 8;

	TYPE
		(* наблюдатель без актора: считает Terminated с причиной byNodeLoss *)
		Probe = POINTER TO RECORD (ActorCore.Ref) lost: INTEGER END;

	PROCEDURE Set (OUT m: ActorNetTls.Member; IN name: ARRAY OF CHAR; b: BYTE);
		VAR i: INTEGER;
	BEGIN
		m.name := name$;
		FOR i := 0 TO LEN(m.fp) - 1 DO m.fp[i] := b END
	END Set;

	PROCEDURE Revoked (net: ActorNetTls.Net): LONGINT;
		VAR sent, read, refused, forged, rejected, revoked: LONGINT;
	BEGIN
		ActorNetTls.Stats(net, sent, read, refused, forged, rejected, revoked);
		RETURN revoked
	END Revoked;

	PROCEDURE TestRevoke*;
	(* Список: отзыв только ушедшего, повтор списка не считает, вернувшийся
	   допущен, повторный уход снова считается. *)
		VAR net: ActorNetTls.Net; res: INTEGER; m: ARRAY 3 OF ActorNetTls.Member;
	BEGIN
		ActorNetTls.New("127.0.0.1:1", net, res);
		UnitAssert.EqualInt(CommStreams.done, res, "сеть");
		Set(m[0], "G0", 10); Set(m[1], "G1", 11); Set(m[2], "G2", 12);
		ActorNetTls.Peer(net, "G1", "127.0.0.1:2");
		ActorNetTls.Peer(net, "G2", "127.0.0.1:3");
		net.SetMembers(m, 3);
		UnitAssert.EqualInt(0, Revoked(net), "первый список никого не отзывает");
		net.SetMembers(m, 2);	(* G2 ушёл *)
		UnitAssert.EqualInt(1, Revoked(net), "уход G2 отозван");
		net.SetMembers(m, 2);
		UnitAssert.EqualInt(1, Revoked(net), "повтор списка не отзывает");
		net.SetMembers(m, 3);	(* G2 вернулся *)
		net.SetMembers(m, 1);	(* ушли G1 и G2 *)
		UnitAssert.EqualInt(3, Revoked(net), "повторный уход G1 и G2 отозван")
	END TestRevoke;

	PROCEDURE TestFileThenList*;
	(* Как в прогоне: сначала полный список сертификатов (14 имён), потом
	   состав из трёх, потом без G1. Уход G1 обязан быть отозван. *)
		VAR net: ActorNetTls.Net; res: INTEGER; m: ARRAY 16 OF ActorNetTls.Member;
	BEGIN
		ActorNetTls.New("127.0.0.1:21", net, res);
		Set(m[0], "G0", 1); Set(m[1], "G1", 2); Set(m[2], "G2", 3); Set(m[3], "R0", 4);
		Set(m[4], "R1", 5); Set(m[5], "R2", 6); Set(m[6], "K0", 7); Set(m[7], "K1", 8);
		Set(m[8], "K2", 9); Set(m[9], "S0", 10); Set(m[10], "S1", 11); Set(m[11], "S2", 12);
		Set(m[12], "S3", 13); Set(m[13], "S4", 14);
		ActorNetTls.Peer(net, "G1", "127.0.0.1:22");
		ActorNetTls.Peer(net, "G2", "127.0.0.1:23");
		net.SetMembers(m, 14);
		net.SetMembers(m, 2);	(* ушли все, кроме G0 и G1: G2 отозван *)
		UnitAssert.EqualInt(1, Revoked(net), "уход G2 из полного списка отозван");
		net.SetMembers(m, 3);	(* G2 вернулся *)
		net.SetMembers(m, 2);	(* G1 ушёл *)
		UnitAssert.EqualInt(2, Revoked(net), "уход G1 после возврата G2 отозван")
	END TestFileThenList;

	PROCEDURE TestEmpty*;
	(* Пустой список: все связи закрыты, но отзывом считается только
	   прежний состав. *)
		VAR net: ActorNetTls.Net; res: INTEGER; m: ARRAY 2 OF ActorNetTls.Member;
	BEGIN
		ActorNetTls.New("127.0.0.1:11", net, res);
		Set(m[0], "G0", 10); Set(m[1], "G1", 11);
		ActorNetTls.Peer(net, "G1", "127.0.0.1:12");
		net.SetMembers(m, 2);
		net.SetMembers(m, 0);
		UnitAssert.EqualInt(1, Revoked(net), "пустой список отозвал G1");
		net.SetMembers(m, 0);
		UnitAssert.EqualInt(1, Revoked(net), "пустой список повторно не отзывает")
	END TestEmpty;

	(* --- переподключения ------------------------------------------------------ *)

	PROCEDURE HexFp (IN hex: ARRAY OF CHAR; OUT fp: ActorNetTls.Fingerprint);
		VAR i: INTEGER;

		PROCEDURE Digit (c: CHAR): INTEGER;
		BEGIN
			IF (c >= "0") & (c <= "9") THEN RETURN ORD(c) - ORD("0")
			ELSE RETURN ORD(c) - ORD("a") + 10
			END
		END Digit;

	BEGIN
		FOR i := 0 TO LEN(fp) - 1 DO
			fp[i] := SHORT(SHORT(Digit(hex[2 * i]) * 16 + Digit(hex[2 * i + 1])))
		END
	END HexFp;

	PROCEDURE Pump (ms: LONGINT);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks();
		WHILE Services.Ticks() - t <= ms DO Services.actionHook.Step; AsyncIO.Poll(0) END
	END Pump;

	PROCEDURE Links (net: ActorNetTls.Net): INTEGER;
		VAR links, readers: INTEGER;
	BEGIN
		ActorNetTls.Counts(net, links, readers); RETURN links
	END Links;

	PROCEDURE Readers (net: ActorNetTls.Net): INTEGER;
		VAR links, readers: INTEGER;
	BEGIN
		ActorNetTls.Counts(net, links, readers); RETURN readers
	END Readers;

	PROCEDURE Free (port: INTEGER): BOOLEAN;
		VAR l: CommStreams.Listener; res: INTEGER; d: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(port, d);
		CommStreams.NewListener("CommTCP", "127.0.0.1:" + d, l, res);
		IF res = CommStreams.done THEN l.Close; RETURN TRUE END;
		RETURN FALSE
	END Free;

	PROCEDURE FreePair (): INTEGER;
	(* Пост: port и port + 1 свободны сейчас. Порт по часам, а не постоянный:
	   прогоны в соседних копиях (amd64 и i386 одновременно) делят сеть. *)
		VAR port, tries: INTEGER;
	BEGIN
		port := 30000 + SHORT(Services.Ticks() MOD 20000) DIV 2 * 2; tries := 0;
		WHILE ~(Free(port) & Free(port + 1)) & (tries < 100) DO
			port := 30000 + (port - 30000 + 2 + 2 * tries) MOD 20000; INC(tries)
		END;
		RETURN port
	END FreePair;

	PROCEDURE TestReconnectReaders*;
	(* Узел A восемь (reconnects) раз рвёт исходящую связь к B (уход B из списка A
	   и возврат) и шлёт кадр заново: у B каждый раз новый читатель, а
	   закрытые уходят из списка — список не растёт с числом переподключений. *)
		VAR ta, tb: ActorNetTls.Net; na, nb: ActorNet.Node; res, i, port: INTEGER;
			m: ARRAY 2 OF ActorNetTls.Member; adrA, adrB: ARRAY 64 OF CHAR;
			frame: ARRAY 5 OF BYTE; t: LONGINT; d: ARRAY 16 OF CHAR;
	BEGIN
		port := FreePair();
		Strings.IntToString(port, d); adrA := "127.0.0.1:" + d;
		Strings.IntToString(port + 1, d); adrB := "127.0.0.1:" + d;
		ActorNetTls.New(adrA, ta, res); UnitAssert.EqualInt(CommStreams.done, res, "сеть A");
		ActorNetTls.New(adrB, tb, res); UnitAssert.EqualInt(CommStreams.done, res, "сеть B");
		ta.ConfigurePem(Actor_devTlsData.RootPem, Actor_devTlsData.ACertPem, Actor_devTlsData.AKeyPem, res);
		UnitAssert.EqualInt(0, res, "настройка A");
		tb.ConfigurePem(Actor_devTlsData.RootPem, Actor_devTlsData.BCertPem, Actor_devTlsData.BKeyPem, res);
		UnitAssert.EqualInt(0, res, "настройка B");
		m[0].name := "A"; HexFp(Actor_devTlsData.AFp, m[0].fp);
		m[1].name := "B"; HexFp(Actor_devTlsData.BFp, m[1].fp);
		ta.SetMembers(m, 2); tb.SetMembers(m, 2);
		na := ActorNet.New("A", ta, 1); ActorNetTls.Attach(ta, na);
		nb := ActorNet.New("B", tb, 2); ActorNetTls.Attach(tb, nb);
		ActorNetTls.Peer(ta, "B", adrB); ActorNetTls.Peer(tb, "A", adrA);
		(* кадр с полем «от кого» = A: читатель B его примет, узел B отвергнет *)
		frame[0] := 0; frame[1] := 1; frame[2] := 0; frame[3] := 65; frame[4] := 0;
		i := 0;
		WHILE i < reconnects DO
			ta.Send("A", "B", frame, LEN(frame));
			t := Services.Ticks();
			WHILE (tb.readFrames <= i) & (Services.Ticks() - t < 5000) DO Pump(1) END;
			UnitAssert.EqualInt(i + 1, SHORT(tb.readFrames), "кадр дошёл после переподключения");
			IF tb.readFrames <= i THEN i := reconnects	(* дальше смысла нет *)
			ELSE
				ta.SetMembers(m, 1);	(* B ушёл из списка A: связь закрыта *)
				t := Services.Ticks();
				WHILE ((Links(ta) > 0) OR (Readers(tb) > 0)) & (Services.Ticks() - t < 5000) DO Pump(1) END;
				UnitAssert.EqualInt(0, Readers(tb), "читатель B закрыт");
				ta.SetMembers(m, 2);	(* B вернулся *)
				INC(i)
			END
		END;
		Pump(50);
		UnitAssert.True(ActorNetTls.Listed(tb) <= 1, "список читателей B не растёт");
		ActorNetTls.Close(ta); ActorNetTls.Close(tb); Pump(50)
	END TestReconnectReaders;

	PROCEDURE (p: Probe) Post (m: ActorCore.Msg; sender: ActorCore.Ref);
	BEGIN
		WITH m: ActorCore.Terminated DO
			IF m.reason = ActorCore.byNodeLoss THEN INC(p.lost) END
		ELSE
		END
	END Post;

	PROCEDURE (p: Probe) AddWatcher (w: ActorCore.Ref);
	END AddWatcher;

	PROCEDURE (p: Probe) RemoveWatcher (w: ActorCore.Ref);
	END RemoveWatcher;

	PROCEDURE (p: Probe) Stop;
	END Stop;

	PROCEDURE TestPauseReportsLoss*;
	(* Узел B не отвечает: рукопожатие A не удаётся, наблюдатель адреса на B
	   получает Terminated (byNodeLoss). После неудачи транспорт полсекунды не
	   начинает нового рукопожатия. Наблюдение, начатое в эту паузу, обязано
	   кончиться тем же Terminated: иначе наблюдатель ждал бы мёртвый узел,
	   пока сам не пошлёт ему что-нибудь ещё. *)
		VAR ta, tb: ActorNetTls.Net; na, nb: ActorNet.Node; res, port: INTEGER;
			m: ARRAY 2 OF ActorNetTls.Member; adrA, adrB: ARRAY 64 OF CHAR;
			cap: ARRAY 256 OF CHAR; w, target: Probe; r: ActorCore.Ref; t, fails: LONGINT;
			d: ARRAY 16 OF CHAR;
	BEGIN
		port := FreePair();
		Strings.IntToString(port, d); adrA := "127.0.0.1:" + d;
		Strings.IntToString(port + 1, d); adrB := "127.0.0.1:" + d;
		ActorNetTls.New(adrA, ta, res); UnitAssert.EqualInt(CommStreams.done, res, "сеть A");
		ActorNetTls.New(adrB, tb, res); UnitAssert.EqualInt(CommStreams.done, res, "сеть B");
		ta.ConfigurePem(Actor_devTlsData.RootPem, Actor_devTlsData.ACertPem, Actor_devTlsData.AKeyPem, res);
		UnitAssert.EqualInt(0, res, "настройка A");
		m[0].name := "A"; HexFp(Actor_devTlsData.AFp, m[0].fp);
		m[1].name := "B"; HexFp(Actor_devTlsData.BFp, m[1].fp);
		ta.SetMembers(m, 2);
		na := ActorNet.New("A", ta, 1); ActorNetTls.Attach(ta, na);
		nb := ActorNet.New("B", tb, 2);
		NEW(target); ActorCore.InitRef(target, "B", "x");
		ActorNet.Export(nb, target, cap);
		ActorNetTls.Close(tb); Pump(50);	(* B больше не слушает: рукопожатие к нему не удастся *)
		ActorNetTls.Peer(ta, "B", adrB);
		r := ActorNet.Import(na, cap); UnitAssert.True(r # NIL, "адрес на B");
		NEW(w); ActorCore.InitRef(w, "A", "w"); w.lost := 0;
		r.AddWatcher(w);	(* просьба наблюдать уходит B: первое рукопожатие *)
		t := Services.Ticks();
		WHILE (w.lost < 1) & (Services.Ticks() - t < 5000) DO Pump(1) END;
		UnitAssert.EqualInt(1, w.lost, "неудачное рукопожатие не дало потери узла");
		fails := ta.hsFail;
		r.AddWatcher(w);	(* снова, сразу: транспорт в паузе *)
		t := Services.Ticks();
		WHILE (w.lost < 2) & (Services.Ticks() - t < 300) DO Pump(1) END;
		UnitAssert.EqualInt(2, w.lost, "кадр в паузу после неудачного рукопожатия пропал молча: наблюдатель не узнал о потере");
		UnitAssert.EqualInt(SHORT(fails), SHORT(ta.hsFail), "в паузу началось новое рукопожатие");
		ActorNetTls.Close(ta); Pump(50)
	END TestPauseReportsLoss;

END Actor_devTls.
