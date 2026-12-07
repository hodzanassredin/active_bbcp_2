MODULE WebQuicCrypto;
(** Защита пакетов QUIC версии 1 (RFC 9001): начальные секреты из идентификатора соединения, ключи, IV и ключ защиты
	заголовка из секрета трафика (метки «quic key», «quic iv», «quic hp»), AEAD пакета (AES-128-GCM, AES-256-GCM,
	ChaCha20-Poly1305), защита заголовка (AES-ECB или ChaCha20), тег целостности Retry.

	Пакет собирает вызывающий: Protect шифрует нагрузку на месте и накладывает защиту заголовка, Unprotect снимает её и
	восстанавливает номер пакета. Ключи и промежуточные буферы модуля общие, нить одна. Время постоянное: ветвлений по
	секретам нет (сравнение тега — в CryptoGcm/CryptoChaCha20).

	Ключевое обновление (key phase) не поддержано: ключ один на уровень (ADR 0132). *)

	IMPORT S := SYSTEM, CryptoTLS, CryptoHKDF, CryptoGcm, CryptoCiphers, CryptoChaCha20;

	CONST
		aes128* = 1; aes256* = 2; chacha* = 3;
		tagLen* = 16;
		maxPacket = 2048;			(* пакет больше не принимается и не строится *)

	TYPE
		Keys* = POINTER TO RECORD
			kind-: INTEGER;
			key: ARRAY 32 OF SHORTCHAR;
			iv: ARRAY 12 OF SHORTCHAR;
			hp: ARRAY 32 OF SHORTCHAR;
			gcm: CryptoGcm.GcmMode;
			hpc: CryptoCiphers.Cipher;
			hash: ARRAY 16 OF SHORTCHAR;	(* имя хэша секрета *)
			sec: ARRAY 48 OF SHORTCHAR; slen: INTEGER	(* секрет трафика: из него — ключи следующей фазы *)
		END;

	VAR
		salt: ARRAY 20 OF SHORTCHAR;
		retryKey, retryNonce: ARRAY 16 OF SHORTCHAR;
		sa: ARRAY maxPacket OF SHORTCHAR;		(* AAD *)
		sp: ARRAY maxPacket OF SHORTCHAR;		(* открытый текст *)
		sc: ARRAY maxPacket OF SHORTCHAR;		(* шифртекст *)

	PROCEDURE Hex (IN h: ARRAY OF CHAR; VAR b: ARRAY OF SHORTCHAR);
		VAR i, v, d, c: INTEGER;
	BEGIN
		i := 0;
		WHILE h[2 * i] # 0X DO
			v := 0;
			FOR d := 0 TO 1 DO
				c := ORD(h[2 * i + d]);
				IF c >= 97 THEN c := c - 87 ELSE c := c - 48 END;
				v := v * 16 + c
			END;
			b[i] := SHORT(CHR(v)); INC(i)
		END
	END Hex;

	PROCEDURE Xor (a, b: INTEGER): INTEGER;
	BEGIN
		RETURN ORD(BITS(a MOD 256) / BITS(b MOD 256))
	END Xor;

	PROCEDURE By (x: INTEGER): BYTE;
	BEGIN
		RETURN S.VAL(BYTE, x)
	END By;

	PROCEDURE Label (IN hash: ARRAY OF SHORTCHAR; IN secret: ARRAY OF SHORTCHAR; slen: INTEGER; IN label: ARRAY OF SHORTCHAR;
			VAR out: ARRAY OF SHORTCHAR; olen: INTEGER);
		VAR empty: ARRAY 1 OF SHORTCHAR; n: INTEGER; ok: BOOLEAN;
	BEGIN
		empty[0] := 0X; n := 0;
		WHILE label[n] # 0X DO INC(n) END;
		ok := CryptoTLS.HKDFExpandLabel(hash, secret, slen, label, n, empty, 0, out, olen);
		ASSERT(ok, 100)
	END Label;

	PROCEDURE Packet (k: Keys; IN hash: ARRAY OF SHORTCHAR; IN secret: ARRAY OF SHORTCHAR; slen: INTEGER);
		(* ключ и IV нагрузки из секрета; секрет запоминается для следующей фазы *)
		VAR keyLen, i: INTEGER; c: CryptoCiphers.Cipher;
	BEGIN
		IF k.kind = aes128 THEN keyLen := 16 ELSE keyLen := 32 END;
		ASSERT(slen <= LEN(k.sec), 20);
		i := 0; WHILE hash[i] # 0X DO k.hash[i] := hash[i]; INC(i) END; k.hash[i] := 0X;
		FOR i := 0 TO slen - 1 DO k.sec[i] := secret[i] END; k.slen := slen;
		Label(hash, secret, slen, "quic key", k.key, keyLen);
		Label(hash, secret, slen, "quic iv", k.iv, 12);
		IF k.kind # chacha THEN
			c := CryptoCiphers.NewCipher("CryptoAES");
			c.InitKey(k.key, 8 * keyLen);
			NEW(k.gcm); k.gcm.SetKey(c)
		END
	END Packet;

	PROCEDURE Derive* (IN hash: ARRAY OF SHORTCHAR; IN secret: ARRAY OF SHORTCHAR; slen, kind: INTEGER; OUT k: Keys);
		(** Ключи пакетов из секрета трафика (RFC 9001, 5.1); hash — «CryptoSHA256» или «CryptoSHA384». *)
		VAR keyLen, i: INTEGER; hpLen: INTEGER;
	BEGIN
		NEW(k); k.kind := kind;
		IF kind = aes128 THEN keyLen := 16 ELSE keyLen := 32 END;
		hpLen := keyLen;
		FOR i := 0 TO 31 DO k.key[i] := 0X; k.hp[i] := 0X END;
		Label(hash, secret, slen, "quic hp", k.hp, hpLen);
		IF kind # chacha THEN
			k.hpc := CryptoCiphers.NewCipher("CryptoAES");
			k.hpc.InitKey(k.hp, 8 * keyLen)
		END;
		Packet(k, hash, secret, slen)
	END Derive;

	PROCEDURE (k: Keys) Next* (OUT n: Keys), NEW;
		(** Ключи следующей фазы (RFC 9001, 6.1): секрет = HKDF-Expand-Label(секрет, «quic ku», «», длина хэша); ключ и IV
			из нового секрета, ключ защиты заголовка прежний. *)
		VAR ns: ARRAY 48 OF SHORTCHAR;
	BEGIN
		Label(k.hash, k.sec, k.slen, "quic ku", ns, k.slen);
		NEW(n); n.kind := k.kind; n.hp := k.hp; n.hpc := k.hpc;
		Packet(n, k.hash, ns, k.slen)
	END Next;

	PROCEDURE Initial* (IN dcid: ARRAY OF BYTE; dlen: INTEGER; OUT client, server: Keys);
		(** Начальные ключи по Destination Connection ID первого Initial клиента (RFC 9001, 5.2). *)
		VAR cid: ARRAY 256 OF SHORTCHAR; prk, cs, ss: ARRAY 32 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO dlen - 1 DO cid[i] := SHORT(CHR(dcid[i] MOD 256)) END;
		CryptoHKDF.Extract("CryptoSHA256", salt, 20, cid, dlen, prk);
		Label("CryptoSHA256", prk, 32, "client in", cs, 32);
		Label("CryptoSHA256", prk, 32, "server in", ss, 32);
		Derive("CryptoSHA256", cs, 32, aes128, client);
		Derive("CryptoSHA256", ss, 32, aes128, server)
	END Initial;

	PROCEDURE (k: Keys) Mask* (IN b: ARRAY OF BYTE; sampleOfs: INTEGER; VAR m: ARRAY OF BYTE), NEW;
		(** Маска защиты заголовка (5 байт) по образцу из 16 байт b[sampleOfs..]. *)
		VAR blk, z, nonce, o: ARRAY 16 OF SHORTCHAR; i: INTEGER; ctr: LONGINT;
	BEGIN
		FOR i := 0 TO 15 DO blk[i] := SHORT(CHR(b[sampleOfs + i] MOD 256)) END;
		IF k.kind # chacha THEN
			k.hpc.Encrypt(blk, 0, 16);
			FOR i := 0 TO 4 DO m[i] := By(ORD(blk[i])) END
		ELSE
			(* счётчик — первые 4 байта образца (little-endian), одноразовый номер — остальные 12 *)
			ctr := ORD(blk[0]) + 256 * ORD(blk[1]) + 65536 * ORD(blk[2]) + 16777216 * LONG(ORD(blk[3]));
			IF ctr >= 2147483648 THEN ctr := ctr - 4294967296 END;
			FOR i := 0 TO 11 DO nonce[i] := blk[4 + i] END;
			FOR i := 0 TO 4 DO z[i] := 0X END;
			CryptoChaCha20.StreamXor(k.hp, nonce, SHORT(ctr), z, 5, o);
			FOR i := 0 TO 4 DO m[i] := By(ORD(o[i])) END
		END
	END Mask;

	PROCEDURE Nonce (k: Keys; pn: LONGINT; VAR n: ARRAY OF SHORTCHAR);
		VAR i: INTEGER; v: LONGINT;
	BEGIN
		FOR i := 0 TO 11 DO n[i] := k.iv[i] END;
		v := pn;
		FOR i := 11 TO 4 BY -1 DO
			n[i] := SHORT(CHR(Xor(ORD(k.iv[i]), SHORT(v MOD 256))));
			v := v DIV 256
		END
	END Nonce;

	PROCEDURE Seal (k: Keys; pn: LONGINT; start, hlen: INTEGER; VAR p: ARRAY OF BYTE; off, plen: INTEGER);
		(* заголовок p[start, start+hlen) — данные для аутентификации; нагрузка p[off, off+plen) заменяется шифртекстом + тег *)
		VAR nonce: ARRAY 12 OF SHORTCHAR; tag: ARRAY 16 OF SHORTCHAR;
	BEGIN
		ASSERT((hlen <= maxPacket) & (plen + tagLen <= maxPacket), 20);
		S.MOVE(S.ADR(p[start]), S.ADR(sa[0]), hlen);
		S.MOVE(S.ADR(p[off]), S.ADR(sp[0]), plen);
		Nonce(k, pn, nonce);
		IF k.kind # chacha THEN
			k.gcm.Nonce(nonce, 12);
			k.gcm.Encrypt(sp, sa, 0, plen, hlen, 128, sc, tag, 0)
		ELSE
			CryptoChaCha20.Encrypt(k.key, nonce, sa, hlen, sp, plen, sc, tag)
		END;
		S.MOVE(S.ADR(sc[0]), S.ADR(p[off]), plen);
		S.MOVE(S.ADR(tag[0]), S.ADR(p[off + plen]), tagLen)
	END Seal;

	PROCEDURE Open (k: Keys; pn: LONGINT; hlen: INTEGER; VAR p: ARRAY OF BYTE; off, clen: INTEGER): BOOLEAN;
		(* шифртекст с тегом p[off, off+clen); при успехе открытый текст — на месте (clen - 16 байт) *)
		VAR nonce: ARRAY 12 OF SHORTCHAR; tag: ARRAY 16 OF SHORTCHAR; res, n: INTEGER; ok: BOOLEAN;
	BEGIN
		n := clen - tagLen;
		IF (n < 0) OR (hlen > maxPacket) OR (n > maxPacket) THEN RETURN FALSE END;
		S.MOVE(S.ADR(p[0]), S.ADR(sa[0]), hlen);
		S.MOVE(S.ADR(p[off]), S.ADR(sc[0]), n);
		S.MOVE(S.ADR(p[off + n]), S.ADR(tag[0]), tagLen);
		Nonce(k, pn, nonce);
		IF k.kind # chacha THEN
			k.gcm.Nonce(nonce, 12);
			k.gcm.Decrypt(sc, sa, tag, 0, n, hlen, 128, sp, 0, res);
			ok := res = 0
		ELSE
			ok := CryptoChaCha20.Decrypt(k.key, nonce, sa, hlen, sc, n, tag, sp)
		END;
		IF ok THEN S.MOVE(S.ADR(sp[0]), S.ADR(p[off]), n) END;
		RETURN ok
	END Open;

	PROCEDURE (k: Keys) Protect* (pn: LONGINT; start, pnOfs, pnLen, plen: INTEGER; VAR p: ARRAY OF BYTE), NEW;
		(** Пакет в p начинается с start (в датаграмме их может быть несколько): заголовок до pnOfs + pnLen (первый байт, номер пакета уже записан в pnLen байт, поле Length — с
			учётом 16 байт тега), затем нагрузка plen байт. Нагрузка шифруется на месте, тег дописывается, затем
			накладывается защита заголовка. Нагрузка вместе с номером не короче 4 байт (образец берётся через 4 байта
			от начала номера): короче — вызывающий дополняет PADDING. *)
		VAR m: ARRAY 5 OF BYTE; hlen, i, first: INTEGER;
	BEGIN
		hlen := pnOfs + pnLen;
		ASSERT(pnLen + plen + tagLen >= 4 + 16, 21);
		Seal(k, pn, start, hlen - start, p, hlen, plen);
		k.Mask(p, pnOfs + 4, m);
		first := p[start] MOD 256;
		IF first >= 128 THEN p[start] := By(Xor(first, ORD(BITS(m[0] MOD 256) * {0..3})))
		ELSE p[start] := By(Xor(first, ORD(BITS(m[0] MOD 256) * {0..4}))) END;
		FOR i := 0 TO pnLen - 1 DO p[pnOfs + i] := By(Xor(p[pnOfs + i] MOD 256, m[1 + i] MOD 256)) END
	END Protect;

	PROCEDURE (k: Keys) Unmask* (VAR p: ARRAY OF BYTE; pnOfs, end: INTEGER; largest: LONGINT; OUT pn: LONGINT;
			OUT pnLen: INTEGER): BOOLEAN, NEW;
		(** Снять защиту заголовка пакета p[0, end) на месте: первый байт (с фазой ключа) и номер пакета; pn — полный номер
			(по наибольшему принятому largest, -1 — нет). FALSE — образец не помещается. Нагрузка не тронута. *)
		VAR m: ARRAY 5 OF BYTE; i, first: INTEGER; trunc, win, hwin, cand, exp: LONGINT;
	BEGIN
		pn := 0; pnLen := 0;
		IF (pnOfs + 4 + 16 > end) OR (end > maxPacket) THEN RETURN FALSE END;
		k.Mask(p, pnOfs + 4, m);
		first := p[0] MOD 256;
		IF first >= 128 THEN first := Xor(first, ORD(BITS(m[0] MOD 256) * {0..3}))
		ELSE first := Xor(first, ORD(BITS(m[0] MOD 256) * {0..4})) END;
		p[0] := By(first);
		pnLen := first MOD 4 + 1;
		trunc := 0;
		FOR i := 0 TO pnLen - 1 DO
			p[pnOfs + i] := By(Xor(p[pnOfs + i] MOD 256, m[1 + i] MOD 256));
			trunc := trunc * 256 + p[pnOfs + i] MOD 256
		END;
		(* RFC 9000, приложение A.3 *)
		win := 1; FOR i := 1 TO 8 * pnLen DO win := win * 2 END;
		hwin := win DIV 2;
		exp := largest + 1;
		cand := (exp DIV win) * win + trunc;
		IF (cand <= exp - hwin) & (cand < 4611686018427387904 - win) THEN cand := cand + win
		ELSIF (cand > exp + hwin) & (cand >= win) THEN cand := cand - win END;
		pn := cand;
		RETURN TRUE
	END Unmask;

	PROCEDURE (k: Keys) OpenBody* (VAR p: ARRAY OF BYTE; pn: LONGINT; hlen, end: INTEGER; OUT plen: INTEGER): BOOLEAN, NEW;
		(** Открыть нагрузку p[hlen, end) пакета с уже снятой защитой заголовка (Unmask) на месте; plen — длина открытой
			нагрузки. FALSE — тег неверен, p не меняется. *)
	BEGIN
		plen := 0;
		IF ~Open(k, pn, hlen, p, hlen, end - hlen) THEN RETURN FALSE END;
		plen := end - hlen - tagLen;
		RETURN TRUE
	END OpenBody;

	PROCEDURE (k: Keys) Unprotect* (VAR p: ARRAY OF BYTE; pnOfs, end: INTEGER; largest: LONGINT; OUT pn: LONGINT;
			OUT pnLen, plen: INTEGER): BOOLEAN, NEW;
		(** Unmask и OpenBody одним вызовом. plen — длина открытой нагрузки, она начинается в pnOfs + pnLen. FALSE: образец
			не помещается или тег неверен. *)
	BEGIN
		plen := 0;
		RETURN k.Unmask(p, pnOfs, end, largest, pn, pnLen) & k.OpenBody(p, pn, pnOfs + pnLen, end, plen)
	END Unprotect;

	PROCEDURE RetryTag* (IN odcid: ARRAY OF BYTE; odlen: INTEGER; IN pkt: ARRAY OF BYTE; plen: INTEGER;
			OUT tag: ARRAY OF BYTE);
		(** Тег целостности Retry (RFC 9001, 5.8) для пакета pkt[0, plen) без тега и исходного DCID клиента. *)
		VAR c: CryptoCiphers.Cipher; g: CryptoGcm.GcmMode; t: ARRAY 16 OF SHORTCHAR; a: ARRAY 1024 OF SHORTCHAR;
			e, o: ARRAY 1 OF SHORTCHAR; i, n: INTEGER;
	BEGIN
		ASSERT(odlen + plen + 1 <= 1024, 20);
		a[0] := SHORT(CHR(odlen)); n := 1;
		FOR i := 0 TO odlen - 1 DO a[n] := SHORT(CHR(odcid[i] MOD 256)); INC(n) END;
		FOR i := 0 TO plen - 1 DO a[n] := SHORT(CHR(pkt[i] MOD 256)); INC(n) END;
		c := CryptoCiphers.NewCipher("CryptoAES"); c.InitKey(retryKey, 128);
		NEW(g); g.SetKey(c); g.Nonce(retryNonce, 12);
		g.Encrypt(e, a, 0, 0, n, 128, o, t, 0);
		FOR i := 0 TO 15 DO tag[i] := By(ORD(t[i])) END
	END RetryTag;

BEGIN
	Hex("38762cf7f55934b34d179ae6a4c80cadccbb7f0a", salt);
	Hex("be0c690b9f66575a1d766b54e368c84e", retryKey);
	Hex("461599d35d632bf2239825bb", retryNonce)
END WebQuicCrypto.
