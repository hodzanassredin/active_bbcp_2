MODULE Web_devQuicCrypto;
(** Тесты WebQuicCrypto по RFC 9001, приложение A: начальные ключи по DCID 8394c8f03e515708, Initial клиента (A.2) и
	сервера (A.3) побайтно (защита и снятие защиты), тег Retry (A.4), короткий заголовок ChaCha20-Poly1305 (A.5);
	восстановление номера пакета (RFC 9000, A.3), AES-256-GCM по кругу, порча любого байта пакета отвергается. *)

	IMPORT S := SYSTEM, WebQuicCrypto, D := Web_devQuicData, UnitAssert;

	VAR
		buf, ref: ARRAY 2048 OF BYTE;
		msg: ARRAY 160 OF CHAR;

	PROCEDURE Dig (c: CHAR): INTEGER;
	BEGIN
		IF (c >= "0") & (c <= "9") THEN RETURN ORD(c) - 48 END;
		RETURN ORD(c) - 87
	END Dig;

	PROCEDURE Load (IN hex: ARRAY OF CHAR; VAR b: ARRAY OF BYTE; at: INTEGER): INTEGER;
		(* hex в b с позиции at; длина в байтах *)
		VAR i, n: INTEGER;
	BEGIN
		n := LEN(hex$) DIV 2;
		FOR i := 0 TO n - 1 DO b[at + i] := S.VAL(BYTE, Dig(hex[2 * i]) * 16 + Dig(hex[2 * i + 1])) END;
		RETURN n
	END Load;

	PROCEDURE Same (IN a, b: ARRAY OF BYTE; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = n
	END Same;

	PROCEDURE Cid (VAR c: ARRAY OF BYTE);
	BEGIN
		c[0] := S.VAL(BYTE, 83H); c[1] := S.VAL(BYTE, 94H); c[2] := S.VAL(BYTE, 0C8H); c[3] := S.VAL(BYTE, 0F0H);
		c[4] := 3EH; c[5] := 51H; c[6] := 57H; c[7] := 08H
	END Cid;

	PROCEDURE EqI (e, a: LONGINT; IN w, t: ARRAY OF CHAR);
	BEGIN
		msg := w$ + t$; UnitAssert.EqualInt(e, a, msg)
	END EqI;

	PROCEDURE Tr (c: BOOLEAN; IN w, t: ARRAY OF CHAR);
	BEGIN
		msg := w$ + t$; UnitAssert.True(c, msg)
	END Tr;

	PROCEDURE ProtectCase (client: BOOLEAN; IN hdr, payload, packet: ARRAY OF CHAR; pnOfs, pnLen: INTEGER; pn: LONGINT;
			padTo: INTEGER; IN what: ARRAY OF CHAR);
		VAR cid: ARRAY 8 OF BYTE; ck, sk, k: WebQuicCrypto.Keys; h, p, total, i, got: INTEGER; pn2: LONGINT;
			pl, pnl: INTEGER; ok: BOOLEAN;
	BEGIN
		Cid(cid); WebQuicCrypto.Initial(cid, 8, ck, sk);
		IF client THEN k := ck ELSE k := sk END;
		h := Load(hdr, buf, 0);
		p := Load(payload, buf, h);
		FOR i := p TO padTo - 1 DO buf[h + i] := 0 END;
		IF padTo > p THEN p := padTo END;
		k.Protect(pn, 0, pnOfs, pnLen, p, buf);
		total := h + p + WebQuicCrypto.tagLen;
		got := Load(packet, ref, 0);
		EqI(got, total, what, ": длина пакета");
		Tr(Same(buf, ref, total), what, ": защищённый пакет совпал с RFC");
		(* снятие защиты тем же ключом: номер по наибольшему принятому pn - 1 *)
		ok := k.Unprotect(buf, pnOfs, total, pn - 1, pn2, pnl, pl);
		Tr(ok, what, ": Unprotect");
		EqI(pn, pn2, what, ": номер пакета");
		EqI(pnLen, pnl, what, ": длина номера");
		EqI(p, pl, what, ": длина нагрузки")
	END ProtectCase;

	PROCEDURE TestClientInitial*;
		(* A.2: нагрузка — CRYPTO-кадр и PADDING до 1162 байт *)
	BEGIN
		ProtectCase(TRUE, D.ClientHdr, D.ClientCrypto, D.ClientPacket, 18, 4, 2, 1162, "A.2 Initial клиента")
	END TestClientInitial;

	PROCEDURE TestServerInitial*;
		(* A.3: номер пакета 1 в двух байтах; образец берётся с третьего байта защищённой нагрузки *)
	BEGIN
		ProtectCase(FALSE, D.ServerHdr, D.ServerPayload, D.ServerPacket, 18, 2, 1, 0, "A.3 Initial сервера")
	END TestServerInitial;

	PROCEDURE TestRetryTag*;
		(* A.4: тег считается по пакету без тега и исходному DCID клиента *)
		VAR cid, tag: ARRAY 16 OF BYTE; n, i: INTEGER; ok: BOOLEAN;
	BEGIN
		Cid(cid);
		n := Load(D.Retry, ref, 0);
		WebQuicCrypto.RetryTag(cid, 8, ref, n - 16, tag);
		ok := TRUE;
		FOR i := 0 TO 15 DO IF tag[i] # ref[n - 16 + i] THEN ok := FALSE END END;
		UnitAssert.True(ok, "A.4: тег целостности Retry совпал с RFC");
		ref[3] := S.VAL(BYTE, ref[3] MOD 256 + 1);
		WebQuicCrypto.RetryTag(cid, 8, ref, n - 16, tag);
		ok := TRUE;
		FOR i := 0 TO 15 DO IF tag[i] # ref[n - 16 + i] THEN ok := FALSE END END;
		UnitAssert.True(~ok, "A.4: порча пакета меняет тег")
	END TestRetryTag;

	PROCEDURE ChaSecret (VAR s: ARRAY OF SHORTCHAR);
		VAR h: ARRAY 64 OF BYTE; i: INTEGER;
	BEGIN
		i := Load("9ac312a7f877468ebe69422748ad00a15443f18203a07d6060f688f30f21632b", h, 0);
		FOR i := 0 TO 31 DO s[i] := SHORT(CHR(h[i] MOD 256)) END
	END ChaSecret;

	PROCEDURE TestChaChaShortHeader*;
		(* A.5: короткий заголовок, номер 654360564 в трёх байтах, PING; ключи из секрета меткой «quic key/iv/hp» *)
		VAR sec: ARRAY 32 OF SHORTCHAR; k: WebQuicCrypto.Keys; n, pl, pnl: INTEGER; pn: LONGINT; ok: BOOLEAN;
	BEGIN
		ChaSecret(sec);
		WebQuicCrypto.Derive("CryptoSHA256", sec, 32, WebQuicCrypto.chacha, k);
		n := Load("4200bff4", buf, 0);
		buf[4] := 1;
		k.Protect(654360564, 0, 1, 3, 1, buf);
		n := Load(D.ChaPacket, ref, 0);
		UnitAssert.EqualInt(21, n, "A.5: длина");
		UnitAssert.True(Same(buf, ref, 21), "A.5: защищённый пакет совпал с RFC");
		ok := k.Unprotect(buf, 1, 21, 654360563, pn, pnl, pl);
		UnitAssert.True(ok, "A.5: Unprotect");
		UnitAssert.EqualInt(654360564, pn, "A.5: номер пакета");
		UnitAssert.EqualInt(3, pnl, "A.5: длина номера");
		UnitAssert.EqualInt(1, pl, "A.5: нагрузка из одного байта");
		UnitAssert.EqualInt(1, buf[4], "A.5: PING")
	END TestChaChaShortHeader;

	PROCEDURE TestPacketNumberDecode*;
		(* RFC 9000, A.3: наибольший принятый a82f30ea, усечённый 9b32 в двух байтах -> a82f9b32 *)
		VAR sec: ARRAY 32 OF SHORTCHAR; k: WebQuicCrypto.Keys; pl, pnl, i: INTEGER; pn: LONGINT; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO 31 DO sec[i] := SHORT(CHR(i + 1)) END;
		WebQuicCrypto.Derive("CryptoSHA256", sec, 32, WebQuicCrypto.aes128, k);
		buf[0] := 41H; buf[1] := S.VAL(BYTE, 9BH); buf[2] := 32H;	(* pnLen 2 *)
		FOR i := 0 TO 20 DO buf[3 + i] := 0 END;
		buf[3] := 1;
		k.Protect(0A82F9B32H, 0, 1, 2, 21, buf);
		ok := k.Unprotect(buf, 1, 3 + 21 + 16, 0A82F30EAH, pn, pnl, pl);
		UnitAssert.True(ok, "Unprotect");
		UnitAssert.EqualInt(0A82F9B32H, pn, "полный номер пакета");
		(* то же при неподходящем largest: номер другой, и тег не сойдётся *)
		buf[0] := 41H; buf[1] := S.VAL(BYTE, 9BH); buf[2] := 32H;
		FOR i := 0 TO 20 DO buf[3 + i] := 0 END;
		k.Protect(0A82F9B32H, 0, 1, 2, 21, buf);
		ok := k.Unprotect(buf, 1, 3 + 21 + 16, 0A82E30EAH, pn, pnl, pl);
		UnitAssert.True(~ok, "номер из другого окна не сходится с тегом")
	END TestPacketNumberDecode;

	PROCEDURE TestAes256AndTamper*;
		(* AES-256-GCM: круг защиты; любой испорченный байт (заголовок, нагрузка, тег) отвергается *)
		VAR sec: ARRAY 48 OF SHORTCHAR; k: WebQuicCrypto.Keys; pl, pnl, i, j, n, rejected: INTEGER; pn: LONGINT; ok: BOOLEAN;
			save: ARRAY 64 OF BYTE;
	BEGIN
		FOR i := 0 TO 47 DO sec[i] := SHORT(CHR(7 * i + 3)) END;
		WebQuicCrypto.Derive("CryptoSHA384", sec, 48, WebQuicCrypto.aes256, k);
		n := 1 + 4 + 30 + 16;
		rejected := 0;
		FOR j := 0 TO n - 1 DO
			buf[0] := 43H; buf[1] := 0; buf[2] := 0; buf[3] := 1; buf[4] := 2;
			FOR i := 0 TO 29 DO buf[5 + i] := S.VAL(BYTE, i) END;
			k.Protect(258, 0, 1, 4, 30, buf);
			FOR i := 0 TO n - 1 DO save[i] := buf[i] END;
			IF j = 0 THEN
				ok := k.Unprotect(buf, 1, n, 257, pn, pnl, pl);
				UnitAssert.True(ok & (pn = 258) & (pl = 30) & (buf[5 + 29] = 29), "круг AES-256-GCM")
			END;
			buf[j] := S.VAL(BYTE, buf[j] MOD 256 + 1);
			IF ~k.Unprotect(buf, 1, n, 257, pn, pnl, pl) THEN INC(rejected) END
		END;
		UnitAssert.EqualInt(n, rejected, "каждый испорченный байт отвергнут")
	END TestAes256AndTamper;

	PROCEDURE TestKeyUpdateNext*;
		(* RFC 9001, A.5 и 6.1: секрет следующей фазы ChaCha20 — 1223504755…81f9 («quic ku»). Нагрузка, защищённая Next,
		   совпадает с защищённой ключами из этого секрета; защита заголовка у Next прежняя (снимается старыми ключами);
		   старые ключи нагрузку новой фазы не открывают. *)
		VAR sec, ku: ARRAY 32 OF SHORTCHAR; k, nk, kk: WebQuicCrypto.Keys; h: ARRAY 64 OF BYTE; i, n, pl, pnl: INTEGER;
			pn: LONGINT; ok: BOOLEAN;
	BEGIN
		ChaSecret(sec);
		WebQuicCrypto.Derive("CryptoSHA256", sec, 32, WebQuicCrypto.chacha, k);
		k.Next(nk);
		n := Load("1223504755036d556342ee9361d253421a826c9ecdf3c7148684b36b714881f9", h, 0);
		FOR i := 0 TO 31 DO ku[i] := SHORT(CHR(h[i] MOD 256)) END;
		WebQuicCrypto.Derive("CryptoSHA256", ku, 32, WebQuicCrypto.chacha, kk);
		n := 1 + 4 + 20;
		buf[0] := 47H; buf[1] := 0; buf[2] := 0; buf[3] := 0; buf[4] := 9;
		FOR i := 0 TO 19 DO buf[5 + i] := S.VAL(BYTE, i + 1) END;
		FOR i := 0 TO n - 1 DO ref[i] := buf[i] END;
		nk.Protect(9, 0, 1, 4, 20, buf);
		kk.Protect(9, 0, 1, 4, 20, ref);
		ok := TRUE; FOR i := 5 TO n + 16 - 1 DO IF buf[i] # ref[i] THEN ok := FALSE END END;
		UnitAssert.True(ok, "нагрузка и тег следующей фазы — по секрету RFC");
		FOR i := 0 TO n + 15 DO ref[i] := buf[i] END;
		ok := k.Unmask(ref, 1, n + 16, 8, pn, pnl);
		UnitAssert.True(ok & (pn = 9) & (pnl = 4) & ((ref[0] MOD 256) DIV 4 MOD 2 = 1), "заголовок снимается прежним ключом, фаза 1");
		UnitAssert.True(~k.OpenBody(ref, pn, 1 + pnl, n + 16, pl), "старые ключи не открывают новую фазу");
		ok := nk.OpenBody(ref, pn, 1 + pnl, n + 16, pl);
		UnitAssert.True(ok & (pl = 20) & (ref[5 + 19] = 20), "новые открывают");
		k.Next(kk); kk.Next(nk); nk.Next(kk);
		ok := kk.Unprotect(buf, 1, n + 16, 8, pn, pnl, pl);
		UnitAssert.True(~ok, "через три фазы ключ другой")
	END TestKeyUpdateNext;

BEGIN
END Web_devQuicCrypto.
