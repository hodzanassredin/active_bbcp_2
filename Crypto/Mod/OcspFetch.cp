MODULE CryptoOcspFetch;
(** Запрос OCSP у ответчика из сертификата (AIA, id-ad-ocsp) по HTTP/1.0 POST или GET (RFC 6960, приложение A.1) и
	степлинг полученного ответа сервером TLS (ADR 0146).

	Ответчик по http или https (ADR 0192): https — клиент CryptoTLSPush поверх того же сокета, контекст tlsCtx (NIL —
	системные корни), тот же предел ms. GET (method = methodGet): base64 запроса с %-кодированием в конце пути, если URL
	целиком не длиннее 255 (RFC 5019, 5); длиннее — POST. Степлинг центров цепочки: RefreshAt(ctx, k, ...) и Stapler.index —
	ответ о k-м сертификате собственной цепочки (Context.SetOcspResponseAt; клиенту уходит в TLS 1.3).

	Refresh(ctx, issuer, strict, ms): лист — собственный сертификат контекста (Context.OwnChain), издатель — issuer или
	следующий сертификат цепочки; запрос с nonce (16 байтов, RFC 8954), ответ проверяется (CheckOcspNonce, CheckOcsp: подпись,
	CertID, срок, статус good) и ставится Context.SetOcspResponse. Неудача не трогает прежний ответ. Обновлять — по сроку
	ответа (nextUpdate, OUT next) — сам вызывающий или автообновление Start.

	Автообновление (ADR 0174): Start(ctx, issuer, strict, ms) ставит Stapler — действие Services.DoLater (второго таймера
	нет). Ответ обновляется заранее: через долю share (промилле) оставшегося до nextUpdate срока; неудача — повтор через
	retry с отступом (удвоение до retryMax), прежний годный ответ остаётся; наступил nextUpdate, а нового ответа нет —
	степлинг снимается (просроченный ответ не отдаётся). Stop снимает действие; CLOSE модуля останавливает все свои
	Stapler (ADR 0167). Часы стены — переменная clock (секунды), тесты её подменяют.

	Клиент TLS (ADR 0169): при загрузке модуль ставит CryptoTLS.ocspAia — тот же Fetch (nonce нестрого: ответ без nonce
	принимается, чужой — нет); включается Context.SetOcspAia(ms), мягкий отказ решает CryptoTLS.

	Ввод-вывод блокирующий с пределом ms: ожидание — CryptoAosCommStreams.onWait (в задаче — уступка), вне задач — занятый
	цикл. Выделяет память (запрос раз в часы, не горячий путь). *)

	IMPORT SYSTEM, Kernel, CommStreams, AosComm := CryptoAosCommStreams, AO := CryptoAosCompat, X509 := CryptoX509,
		CryptoTLS, Push := CryptoTLSPush, B64 := CryptoBase64, Dates := CryptoAosDates, Rng := CryptoFortunaRng, Services;

	CONST
		ok* = 0;
		badUrl* = 1;	(** URL не http[s]://хост[:порт][/путь] или длиннее 255 *)
		noConnect* = 2;	(** соединение не открылось (https: и рукопожатие TLS не прошло) *)
		timeout* = 3;	(** предел времени вышел *)
		badHttp* = 4;	(** ответ HTTP не 200, без тела или не разобран *)
		tooLarge* = 5;	(** тело ответа больше буфера *)
		noUrl* = 6;	(** у сертификата нет URL ответчика OCSP *)
		noIssuer* = 7;	(** нет собственного сертификата или издателя *)
		badRequest* = 8;	(** запрос не собран (MakeOcspRequest) *)
		badResponse* = 9;	(** ответ не разобран (ReadOcsp) или сервер TLS его не принял *)
		checkFailed* = 100;	(** 100 + код CryptoX509: проверка ответа (ErrNonce, ErrRevoked, ErrBadSignature, ...) *)

		maxResp* = 65536;	(** предел ответа HTTP целиком *)

		methodPost* = 0;	(** Fetch шлёт POST (по умолчанию) *)
		methodGet* = 1;	(** Fetch шлёт GET, если URL с запросом не длиннее 255, иначе POST (RFC 5019, 5) *)
		nonceLen = 16;

	TYPE
		Bytes = ARRAY OF BYTE;
		Head = ARRAY 4096 OF BYTE;

	TYPE
		Stapler* = POINTER TO RECORD (Services.Action)
		(** Автообновление степлинга одного контекста сервера. Настройки можно менять до и после Start. *)
			share*: INTEGER;	(** доля оставшегося срока ответа, после которой обновлять, промилле (1..1000; 500) *)
			retryMin*, retryMax*: INTEGER;	(** повтор после неудачи, с: первый и предел удвоения (60, 3600) *)
			noNextSecs*: INTEGER;	(** ответ без nextUpdate: обновлять через столько секунд (3600) *)
			lastRes-: INTEGER;	(** итог последнего обновления (как у Refresh; -1 — ещё не было) *)
			refreshes-, fails-: INTEGER;	(** удачные обновления; неудачи подряд *)
			expires-: LONGINT;	(** nextUpdate поставленного нами ответа, с (clock); 0 — ответа нет или срок не указан *)
			due-: LONGINT;	(** когда следующий шаг, с (clock) *)
			running-: BOOLEAN;
			index*: INTEGER;	(** какой сертификат собственной цепочки: 0 — лист (по умолчанию), k — k-й центр (RefreshAt) *)
			ctx: CryptoTLS.Context; issuer: X509.Certificate; strict, has: BOOLEAN; ms: INTEGER;
			refreshAt, retry: LONGINT;
			link: Stapler
		END;

		PostProc* = PROCEDURE (IN url: ARRAY OF SHORTCHAR; IN req: ARRAY OF SHORTCHAR; rlen: INTEGER;
			VAR resp: ARRAY OF SHORTCHAR; OUT ofs, len: INTEGER; ms: INTEGER): INTEGER;

	VAR
		mutations*: SET;	(** порчи для тестов: mutNoNonceCheck *)
		post*: PostProc;	(** транспорт Fetch: Post; тесты подменяют ответчика *)
		get*: PostProc;	(** транспорт Fetch при method = methodGet: Get *)
		method*: INTEGER;	(** methodPost (по умолчанию) или methodGet *)
		tlsCtx*: CryptoTLS.Context;	(** клиент https-ответчика: корни; NIL — CryptoTLS.SystemContext() *)
		clock*: PROCEDURE (): LONGINT;	(** часы стены автообновления, с (как Dates.Now у CheckOcsp); тесты подменяют *)
		staplers: Stapler;	(* запущенные Start: CLOSE их останавливает *)

	CONST
		mutNoNonceCheck* = 0;	(** nonce ответа не сверяется *)
		mutNoDrop* = 1;	(** автообновление: просроченный ответ не снимается *)
		mutDropOnFail* = 2;	(** автообновление: неудача снимает прежний ответ *)
		mutNoRemove* = 3;	(** Stop не снимает действие из Services *)
		mutNoEarly* = 4;	(** обновление только в nextUpdate (доля share не действует) *)
		mutGetRaw* = 5;	(** GET: base64 в пути без %-кодирования «+», «/», «=» *)
		mutTlsNoVerify* = 6;	(** https: сертификат ответчика не проверяется (пустое имя для проверки) *)

	PROCEDURE ParseUrlTls* (IN url: ARRAY OF SHORTCHAR; OUT adr, host, path: ARRAY OF CHAR; OUT tls: BOOLEAN): BOOLEAN;
	(** http[s]://хост[:порт][/путь] -> adr «хост:порт» (порт 80, для https 443 по умолчанию), host — для заголовка Host,
		path (по умолчанию «/»), tls — https. Пост: FALSE — другая схема или не помещается. *)
		VAR i, j, k, n, h: INTEGER; port: BOOLEAN; pre: ARRAY 9 OF SHORTCHAR;
	BEGIN
		adr := ""; host := ""; path := ""; tls := FALSE;
		n := 0; WHILE (n < LEN(url)) & (url[n] # 0X) DO INC(n) END;
		IF (n <= 7) OR (n > 255) THEN RETURN FALSE END;
		tls := CAP(url[4]) = "S";
		IF tls THEN pre := "https://"; h := 8 ELSE pre := "http://"; h := 7 END;
		FOR i := 0 TO h - 1 DO IF CAP(url[i]) # CAP(pre[i]) THEN RETURN FALSE END END;
		i := h; j := 0; port := FALSE;
		WHILE (i < n) & (url[i] # "/") DO
			IF (url[i] <= " ") OR (url[i] = "@") OR (url[i] = "?") OR (url[i] = "#") THEN RETURN FALSE END;
			IF url[i] = ":" THEN port := TRUE END;
			IF j >= MIN(LEN(adr), LEN(host)) - 4 THEN RETURN FALSE END;
			adr[j] := url[i]; host[j] := url[i]; INC(i); INC(j)
		END;
		IF (j = 0) OR (adr[0] = ":") OR (adr[j - 1] = ":") THEN RETURN FALSE END;
		host[j] := 0X;
		IF ~port & tls THEN adr[j] := ":"; adr[j + 1] := "4"; adr[j + 2] := "4"; adr[j + 3] := "3"; INC(j, 4)
		ELSIF ~port THEN adr[j] := ":"; adr[j + 1] := "8"; adr[j + 2] := "0"; INC(j, 3)
		END;
		adr[j] := 0X;
		k := 0;
		IF i = n THEN path := "/"
		ELSE
			WHILE i < n DO
				IF (url[i] <= " ") OR (k >= LEN(path) - 1) THEN RETURN FALSE END;
				path[k] := url[i]; INC(i); INC(k)
			END;
			path[k] := 0X
		END;
		RETURN TRUE
	END ParseUrlTls;

	PROCEDURE ParseUrl* (IN url: ARRAY OF SHORTCHAR; OUT adr, host, path: ARRAY OF CHAR): BOOLEAN;
	(** Только http://хост[:порт][/путь] (как ParseUrlTls без https). *)
		VAR tls: BOOLEAN;
	BEGIN
		RETURN ParseUrlTls(url, adr, host, path, tls) & ~tls
	END ParseUrl;

	PROCEDURE GetUrl* (IN url: ARRAY OF SHORTCHAR; IN req: ARRAY OF SHORTCHAR; rlen: INTEGER; OUT full: ARRAY OF SHORTCHAR): BOOLEAN;
	(** URL запроса GET (RFC 6960, A.1): url, «/» (если url им не кончается) и base64 запроса req[0 .. rlen-1] с
		%-кодированием «+», «/», «=». Пост: FALSE — длиннее 255 знаков или не помещается в full (тогда — POST). *)
		VAR b: ARRAY 1024 OF SHORTCHAR; i, n, k: INTEGER; hex: ARRAY 17 OF SHORTCHAR; ch: SHORTCHAR;
	BEGIN
		full := ""; hex := "0123456789ABCDEF";
		IF (rlen <= 0) OR (rlen > 600) OR (rlen > LEN(req)) THEN RETURN FALSE END;
		B64.Encode(req, rlen, b);
		n := 0; WHILE (n < LEN(url)) & (url[n] # 0X) DO INC(n) END;
		IF (n = 0) OR (n >= LEN(full)) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO full[i] := url[i] END;
		k := n;
		IF url[n - 1] # "/" THEN full[k] := "/"; INC(k) END;
		i := 0;
		WHILE b[i] # 0X DO
			ch := b[i];
			IF ((ch = "+") OR (ch = "/") OR (ch = "=")) & ~(mutGetRaw IN mutations) THEN
				IF k + 3 > 255 THEN RETURN FALSE END;
				full[k] := "%"; full[k + 1] := hex[ORD(ch) DIV 16]; full[k + 2] := hex[ORD(ch) MOD 16]; INC(k, 3)
			ELSE
				IF k + 1 > 255 THEN RETURN FALSE END;
				full[k] := ch; INC(k)
			END;
			INC(i)
		END;
		IF k >= LEN(full) THEN RETURN FALSE END;
		full[k] := 0X;
		RETURN TRUE
	END GetUrl;

	PROCEDURE Lower (ch: SHORTCHAR): SHORTCHAR;
	BEGIN
		IF (ch >= "A") & (ch <= "Z") THEN RETURN SHORT(CHR(ORD(ch) + 32)) END;
		RETURN ch
	END Lower;

	PROCEDURE HttpBody* (IN b: ARRAY OF SHORTCHAR; n: INTEGER; OUT ofs, len: INTEGER; OUT complete: BOOLEAN): INTEGER;
	(** Ответ HTTP/1.x в b[0 .. n-1]: строка состояния 200, заголовки до пустой строки, Content-Length (если есть).
		Пост: ok — тело b[ofs .. ofs+len-1], complete — тело пришло целиком (по Content-Length; без него — всё, что есть);
		badHttp — не 200 или заголовок неверен; timeout — заголовки ещё не дочитаны (ofs = -1). *)
		VAR i, j, e, code, clen, ls: INTEGER; m: BOOLEAN; cl: ARRAY 16 OF SHORTCHAR;
	BEGIN
		cl := "content-length:";
		ofs := -1; len := 0; complete := FALSE;
		e := -1; i := 0;
		WHILE (e < 0) & (i + 3 < n) DO
			IF (b[i] = 0DX) & (b[i + 1] = 0AX) & (b[i + 2] = 0DX) & (b[i + 3] = 0AX) THEN e := i END;
			INC(i)
		END;
		IF e < 0 THEN RETURN timeout END;
		IF (e < 12) OR (b[0] # "H") OR (b[1] # "T") OR (b[2] # "T") OR (b[3] # "P") OR (b[4] # "/") THEN RETURN badHttp END;
		i := 5; WHILE (i < e) & (b[i] # " ") DO INC(i) END;
		IF i + 4 > e THEN RETURN badHttp END;
		code := 0;
		FOR j := i + 1 TO i + 3 DO
			IF (b[j] < "0") OR (b[j] > "9") THEN RETURN badHttp END;
			code := code * 10 + ORD(b[j]) - ORD("0")
		END;
		IF code # 200 THEN RETURN badHttp END;
		clen := -1;
		ls := i;
		WHILE ls < e DO
			IF (b[ls] = 0DX) & (b[ls + 1] = 0AX) THEN
				INC(ls, 2);
				m := ls + 15 <= e;
				j := 0;
				WHILE m & (j < 15) DO m := Lower(b[ls + j]) = cl[j]; INC(j) END;
				IF m THEN
					j := ls + 15;
					WHILE (j < e) & (b[j] = " ") DO INC(j) END;
					IF (j >= e) OR (b[j] < "0") OR (b[j] > "9") THEN RETURN badHttp END;
					clen := 0;
					WHILE (j < e) & (b[j] >= "0") & (b[j] <= "9") DO
						IF clen > maxResp THEN RETURN tooLarge END;
						clen := clen * 10 + ORD(b[j]) - ORD("0"); INC(j)
					END
				END
			ELSE INC(ls)
			END
		END;
		ofs := e + 4; len := n - ofs;
		IF clen >= 0 THEN
			IF len >= clen THEN len := clen; complete := TRUE END
		ELSE complete := TRUE
		END;
		RETURN ok
	END HttpBody;

	PROCEDURE Put (VAR b: ARRAY OF SHORTCHAR; VAR p: INTEGER; IN s: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < LEN(s)) & (s[i] # 0X) DO b[p] := SHORT(s[i]); INC(p); INC(i) END
	END Put;

	PROCEDURE PutInt (VAR b: ARRAY OF SHORTCHAR; VAR p: INTEGER; x: INTEGER);
		VAR d: ARRAY 12 OF SHORTCHAR; k: INTEGER;
	BEGIN
		k := 0; REPEAT d[k] := SHORT(CHR(ORD("0") + x MOD 10)); x := x DIV 10; INC(k) UNTIL x = 0;
		WHILE k > 0 DO DEC(k); b[p] := d[k]; INC(p) END
	END PutInt;

	PROCEDURE PlainExchange (s: CommStreams.Stream; IN head: ARRAY OF BYTE; p: INTEGER; VAR resp: ARRAY OF SHORTCHAR;
			OUT ofs, len: INTEGER; t0: LONGINT; ms: INTEGER): INTEGER;
	(* http: head[0 .. p-1] в сокет, ответ целиком в resp *)
		VAR i, w, n, got, res: INTEGER; complete: BOOLEAN;
	BEGIN
		ofs := 0; len := 0;
		i := 0;
		WHILE (i < p) & s.IsConnected() & (Kernel.Time() - t0 < ms) DO
			s.WriteBytes(head, i, p - i, w);
			IF w > 0 THEN INC(i, w) ELSIF AosComm.onWait # NIL THEN AosComm.onWait(s, TRUE) END
		END;
		IF i < p THEN IF Kernel.Time() - t0 >= ms THEN RETURN timeout END; RETURN noConnect END;
		n := 0; complete := FALSE; res := timeout;
		LOOP
			IF n >= LEN(resp) THEN res := tooLarge; EXIT END;
			s.ReadBytes(SYSTEM.VAL(Bytes, resp), n, LEN(resp) - n, got);
			IF got > 0 THEN
				INC(n, got);
				res := HttpBody(resp, n, ofs, len, complete);
				IF (res # ok) & (res # timeout) THEN EXIT END;
				IF complete & (res = ok) & (len > 0) THEN EXIT END
			ELSIF ~s.IsConnected() THEN
				res := HttpBody(resp, n, ofs, len, complete);
				IF res = timeout THEN res := badHttp END;
				EXIT
			ELSIF Kernel.Time() - t0 >= ms THEN res := timeout; EXIT
			ELSIF AosComm.onWait # NIL THEN AosComm.onWait(s, FALSE)
			END
		END;
		IF (res = ok) & (~complete OR (len = 0)) THEN res := badHttp END;
		RETURN res
	END PlainExchange;

	PROCEDURE TlsExchange (s: CommStreams.Stream; IN host: ARRAY OF CHAR; IN head: ARRAY OF BYTE; p: INTEGER;
			VAR resp: ARRAY OF SHORTCHAR; OUT ofs, len: INTEGER; t0: LONGINT; ms: INTEGER): INTEGER;
	(* https: клиент CryptoTLSPush поверх сокета s; имя для SNI и проверки — host без порта *)
		VAR t: Push.Session; ctx: CryptoTLS.Context; name: ARRAY 256 OF SHORTCHAR; io: ARRAY 4096 OF BYTE;
			i, k, w, n, got, res: INTEGER; sent, complete, moved: BOOLEAN;
	BEGIN
		ofs := 0; len := 0;
		i := 0; WHILE (host[i] # 0X) & (host[i] # ":") DO name[i] := SHORT(host[i]); INC(i) END;
		name[i] := 0X;
		IF mutTlsNoVerify IN mutations THEN name[0] := 0X END;
		ctx := tlsCtx; IF ctx = NIL THEN ctx := CryptoTLS.SystemContext() END;
		t := Push.NewClient(ctx, name);
		sent := FALSE; n := 0; complete := FALSE; res := timeout;
		LOOP
			moved := FALSE;
			t.Output(io, 0, LEN(io), k);
			IF k > 0 THEN
				s.WriteBytes(io, 0, k, w);
				IF w > 0 THEN t.Consumed(w); moved := TRUE END
			END;
			IF ~sent & t.Established() THEN
				IF ~t.Write(head, 0, p) THEN res := noConnect; EXIT END;
				sent := TRUE; moved := TRUE
			END;
			IF t.PlainAvailable() > 0 THEN
				IF n >= LEN(resp) THEN res := tooLarge; EXIT END;
				t.ReadPlain(SYSTEM.VAL(Bytes, resp), n, LEN(resp) - n, got);
				INC(n, got); moved := TRUE;
				res := HttpBody(resp, n, ofs, len, complete);
				IF (res # ok) & (res # timeout) THEN EXIT END;
				IF complete & (res = ok) & (len > 0) THEN EXIT END
			END;
			IF ~moved THEN
				s.ReadBytes(io, 0, LEN(io), got);
				IF got > 0 THEN t.Feed(io, 0, got); t.Step
				ELSIF ~sent & (t.dead OR ~s.IsConnected()) THEN res := noConnect; EXIT
				ELSIF t.PeerClosed() OR t.dead OR ~s.IsConnected() THEN
					res := HttpBody(resp, n, ofs, len, complete);
					IF res = timeout THEN res := badHttp END;
					EXIT
				ELSIF Kernel.Time() - t0 >= ms THEN res := timeout; EXIT
				ELSIF AosComm.onWait # NIL THEN AosComm.onWait(s, FALSE)
				END
			END
		END;
		IF (res = ok) & (~complete OR (len = 0)) THEN res := badHttp END;
		RETURN res
	END TlsExchange;

	PROCEDURE Request (IN url: ARRAY OF SHORTCHAR; IN req: ARRAY OF SHORTCHAR; rlen: INTEGER; get: BOOLEAN;
			VAR resp: ARRAY OF SHORTCHAR; OUT ofs, len: INTEGER; ms: INTEGER): INTEGER;
		VAR adr, host, path: ARRAY 256 OF CHAR; full: ARRAY 512 OF SHORTCHAR; s: CommStreams.Stream; res, p, i: INTEGER;
			t0: LONGINT; head: ARRAY 4096 OF SHORTCHAR; tls: BOOLEAN; fa, fh: ARRAY 256 OF CHAR;
	BEGIN
		ofs := 0; len := 0;
		IF ~ParseUrlTls(url, adr, host, path, tls) THEN RETURN badUrl END;
		IF (rlen <= 0) OR (rlen > LEN(req)) OR (rlen > 3072) THEN RETURN badHttp END;
		p := 0;
		IF get THEN
			IF ~GetUrl(url, req, rlen, full) OR ~ParseUrlTls(full, fa, fh, path, tls) THEN RETURN badUrl END;
			Put(head, p, "GET "); Put(head, p, path); Put(head, p, " HTTP/1.0" + 0DX + 0AX)
		ELSE
			Put(head, p, "POST "); Put(head, p, path); Put(head, p, " HTTP/1.0" + 0DX + 0AX)
		END;
		Put(head, p, "Host: "); Put(head, p, host); Put(head, p, 0DX + 0AX);
		IF ~get THEN Put(head, p, "Content-Type: application/ocsp-request" + 0DX + 0AX) END;
		Put(head, p, "Accept: application/ocsp-response" + 0DX + 0AX);
		Put(head, p, "Connection: close" + 0DX + 0AX);
		IF get THEN Put(head, p, 0DX + 0AX)
		ELSE
			Put(head, p, "Content-Length: "); PutInt(head, p, rlen); Put(head, p, 0DX + 0AX + 0DX + 0AX);
			FOR i := 0 TO rlen - 1 DO head[p + i] := req[i] END;
			INC(p, rlen)
		END;
		CommStreams.NewStream("CommTCP", "", adr, s, res);
		IF (res # 0) OR (s = NIL) THEN RETURN noConnect END;
		t0 := Kernel.Time();
		IF tls THEN res := TlsExchange(s, host, SYSTEM.VAL(Head, head), p, resp, ofs, len, t0, ms)
		ELSE res := PlainExchange(s, SYSTEM.VAL(Head, head), p, resp, ofs, len, t0, ms)
		END;
		s.Close;
		RETURN res
	END Request;

	PROCEDURE Post* (IN url: ARRAY OF SHORTCHAR; IN req: ARRAY OF SHORTCHAR; rlen: INTEGER; VAR resp: ARRAY OF SHORTCHAR;
			OUT ofs, len: INTEGER; ms: INTEGER): INTEGER;
	(** POST req[0 .. rlen-1] (application/ocsp-request) на url (http или https); ответ HTTP целиком в resp, тело —
		resp[ofs .. ofs+len-1]. Пост: ok, badUrl, noConnect, timeout, badHttp, tooLarge. *)
	BEGIN
		RETURN Request(url, req, rlen, FALSE, resp, ofs, len, ms)
	END Post;

	PROCEDURE Get* (IN url: ARRAY OF SHORTCHAR; IN req: ARRAY OF SHORTCHAR; rlen: INTEGER; VAR resp: ARRAY OF SHORTCHAR;
			OUT ofs, len: INTEGER; ms: INTEGER): INTEGER;
	(** GET на GetUrl(url, req, rlen) (RFC 6960, A.1); остальное как у Post. badUrl — URL с запросом длиннее 255. *)
	BEGIN
		RETURN Request(url, req, rlen, TRUE, resp, ofs, len, ms)
	END Get;

	PROCEDURE Fetch* (leaf, issuer: X509.Certificate; IN url: ARRAY OF SHORTCHAR; strict: BOOLEAN; ms: INTEGER;
			OUT der: POINTER TO ARRAY OF SHORTCHAR; OUT next: Dates.DateTime; OUT hasNext: BOOLEAN): INTEGER;
	(** Запросить у url ответ OCSP о leaf (издатель issuer) с nonce и проверить его: nonce (strict — ответ без nonce не
		принимается), CertID, подпись, срок, статус good. Пост: ok — der — OCSPResponse как пришёл, next — nextUpdate записи
		(hasNext); иначе der = NIL и код (Post, badRequest, badResponse, checkFailed + код CryptoX509). *)
		VAR req: ARRAY 512 OF SHORTCHAR; nonce: ARRAY nonceLen OF SHORTCHAR; resp: POINTER TO ARRAY OF SHORTCHAR;
			rl, ofs, len, res, i: INTEGER; o: X509.Ocsp; err: INTEGER; full: ARRAY 512 OF SHORTCHAR;
	BEGIN
		der := NIL; hasNext := FALSE;
		Rng.Generate(nonce, 0, nonceLen);
		IF ~X509.MakeOcspRequest(leaf, issuer, nonce, nonceLen, req, rl) THEN RETURN badRequest END;
		NEW(resp, maxResp);
		IF (method = methodGet) & GetUrl(url, req, rl, full) THEN res := get(url, req, rl, resp^, ofs, len, ms)
		ELSE res := post(url, req, rl, resp^, ofs, len, ms)
		END;
		IF res # ok THEN RETURN res END;
		NEW(der, len);
		FOR i := 0 TO len - 1 DO der[i] := resp[ofs + i] END;
		o := X509.ReadOcsp(der^, 0, len, err);
		IF o = NIL THEN der := NIL; RETURN checkFailed + err END;
		IF ~(mutNoNonceCheck IN mutations) THEN
			err := X509.CheckOcspNonce(o, nonce, nonceLen, strict);
			IF err # X509.Ok THEN der := NIL; RETURN checkFailed + err END
		END;
		err := X509.CheckOcsp(o, leaf, issuer, {});
		IF err # X509.Ok THEN der := NIL; RETURN checkFailed + err END;
		FOR i := 0 TO LEN(o.singles^) - 1 DO
			IF o.singles[i].hasNext & ~hasNext THEN next := o.singles[i].nextUpdate; hasNext := TRUE END
		END;
		RETURN ok
	END Fetch;

	PROCEDURE RefreshAt* (ctx: CryptoTLS.Context; k: INTEGER; issuer: X509.Certificate; strict: BOOLEAN; ms: INTEGER;
			OUT next: Dates.DateTime; OUT hasNext: BOOLEAN): INTEGER;
	(** Сервер TLS: взять ответ OCSP о k-м сертификате собственной цепочки ctx (0 — лист, 1.. — центры) у ответчика из его
		AIA и поставить для степлинга (Context.SetOcspResponseAt). issuer = NIL — издатель ищется в цепочке ctx (у старшего
		центра его обычно там нет — корень передаётся явно). Пост: ok — ответ поставлен (next — когда обновить); иначе
		прежний ответ на месте, код — noIssuer (нет k-го сертификата или издателя), noUrl или как у Fetch. *)
		VAR cert: X509.Certificate; der: POINTER TO ARRAY OF SHORTCHAR; res, i: INTEGER;
	BEGIN
		hasNext := FALSE;
		IF (ctx = NIL) OR (k < 0) OR (k >= CryptoTLS.maxStaples) THEN RETURN noIssuer END;
		cert := ctx.OwnChain(); i := 0;
		WHILE (cert # NIL) & (i < k) DO cert := cert.next; INC(i) END;
		IF cert = NIL THEN RETURN noIssuer END;
		IF issuer = NIL THEN issuer := X509.IssuerOf(cert, cert.next, NIL) END;
		IF issuer = NIL THEN RETURN noIssuer END;
		IF cert.ocspUrl = NIL THEN RETURN noUrl END;
		res := Fetch(cert, issuer, cert.ocspUrl^, strict, ms, der, next, hasNext);
		IF res # ok THEN RETURN res END;
		IF ~ctx.SetOcspResponseAt(k, der^, LEN(der^)) THEN hasNext := FALSE; RETURN badResponse END;
		RETURN ok
	END RefreshAt;

	PROCEDURE Refresh* (ctx: CryptoTLS.Context; issuer: X509.Certificate; strict: BOOLEAN; ms: INTEGER;
			OUT next: Dates.DateTime; OUT hasNext: BOOLEAN): INTEGER;
	(** RefreshAt для листа (k = 0). *)
	BEGIN
		RETURN RefreshAt(ctx, 0, issuer, strict, ms, next, hasNext)
	END Refresh;

	PROCEDURE ClientCheck (leaf, issuer: X509.Certificate; ms: INTEGER): INTEGER;
	(* CryptoTLS.ocspAia: X509.Ok — good; код CryptoX509 — ответ разобран и не принят; -1 — ответа нет (сеть, срок, HTTP,
		ответ не разобран) *)
		VAR der: POINTER TO ARRAY OF SHORTCHAR; next: Dates.DateTime; hasNext: BOOLEAN; res: INTEGER;
	BEGIN
		IF (leaf = NIL) OR (issuer = NIL) OR (leaf.ocspUrl = NIL) THEN RETURN -1 END;
		res := Fetch(leaf, issuer, leaf.ocspUrl^, FALSE, ms, der, next, hasNext);
		IF res = ok THEN RETURN X509.Ok
		ELSIF (res > checkFailed) & (res # checkFailed + X509.ErrMalformed) THEN RETURN res - checkFailed
		ELSE RETURN -1
		END
	END ClientCheck;

	PROCEDURE Secs* (IN dt: Dates.DateTime): LONGINT;
	(** Секунды от 1970-01-01 00:00 по полям dt (григорианский календарь). *)
		VAR y, m, era, yoe, doy, doe: LONGINT;
	BEGIN
		y := dt.year; m := dt.month;
		IF m <= 2 THEN DEC(y) END;
		era := y DIV 400; yoe := y - era * 400;
		IF m > 2 THEN doy := (153 * (m - 3) + 2) DIV 5 + dt.day - 1 ELSE doy := (153 * (m + 9) + 2) DIV 5 + dt.day - 1 END;
		doe := yoe * 365 + yoe DIV 4 - yoe DIV 100 + doy;
		RETURN ((era * 146097 + doe - 719468) * 24 + dt.hour) * 3600 + dt.minute * 60 + dt.second
	END Secs;

	PROCEDURE WallClock (): LONGINT;
		VAR dt: Dates.DateTime;
	BEGIN
		Dates.NowInto(dt);
		RETURN Secs(dt)
	END WallClock;

	PROCEDURE (s: Stapler) Step*, NEW;
	(** Один шаг автообновления по clock: снять просроченный ответ, обновить, если пора, и поставить следующий шаг
		(при running). Его зовёт действие Services; тесты зовут прямо с подменёнными часами. *)
		VAR now, left: LONGINT; next: Dates.DateTime; hasNext: BOOLEAN; res: INTEGER; z: ARRAY 1 OF SHORTCHAR;
	BEGIN
		now := clock();
		IF s.has & (s.expires > 0) & (now >= s.expires) & ~(mutNoDrop IN mutations) THEN
			IF s.ctx.SetOcspResponseAt(s.index, z, 0) THEN END;
			s.has := FALSE; s.expires := 0
		END;
		IF ~s.has OR (now >= s.refreshAt) THEN
			res := RefreshAt(s.ctx, s.index, s.issuer, s.strict, s.ms, next, hasNext);
			s.lastRes := res;
			IF res = ok THEN
				INC(s.refreshes); s.fails := 0; s.has := TRUE;
				IF hasNext THEN
					s.expires := Secs(next); left := s.expires - now;
					IF left < 0 THEN left := 0 END;
					IF mutNoEarly IN mutations THEN s.refreshAt := s.expires
					ELSE s.refreshAt := now + left * MAX(1, MIN(1000, s.share)) DIV 1000
					END
				ELSE s.expires := 0; s.refreshAt := now + MAX(1, s.noNextSecs)
				END
			ELSE
				INC(s.fails);
				IF (mutDropOnFail IN mutations) & s.has THEN
					IF s.ctx.SetOcspResponseAt(s.index, z, 0) THEN END; s.has := FALSE; s.expires := 0
				END;
				IF (s.fails = 1) OR (s.retry < 1) THEN s.retry := MAX(1, s.retryMin) END;
				s.refreshAt := now + s.retry;
				s.retry := MIN(2 * s.retry, MAX(s.retryMin, s.retryMax))
			END
		END;
		s.due := s.refreshAt;
		IF s.has & (s.expires > 0) & (s.expires < s.due) THEN s.due := s.expires END;
		IF s.due < now THEN s.due := now END;
		IF s.running THEN Services.DoLater(s, Services.Ticks() + (s.due - now) * Services.resolution) END
	END Step;

	PROCEDURE (s: Stapler) Do-;
	BEGIN
		s.Step
	END Do;

	PROCEDURE (s: Stapler) Stop*, NEW;
	(** Остановить автообновление: действие снимается из Services (ADR 0167). Поставленный ответ остаётся. *)
		VAR p: Stapler;
	BEGIN
		s.running := FALSE;
		IF ~(mutNoRemove IN mutations) THEN Services.RemoveAction(s) END;
		IF staplers = s THEN staplers := s.link
		ELSE
			p := staplers; WHILE (p # NIL) & (p.link # s) DO p := p.link END;
			IF p # NIL THEN p.link := s.link END
		END;
		s.link := NIL
	END Stop;

	PROCEDURE New* (ctx: CryptoTLS.Context; issuer: X509.Certificate; strict: BOOLEAN; ms: INTEGER): Stapler;
	(** Автообновление для ctx (issuer, strict, ms — как у Refresh), не запущено: настройки по умолчанию. *)
		VAR s: Stapler;
	BEGIN
		ASSERT(ctx # NIL, 20);
		NEW(s); s.ctx := ctx; s.issuer := issuer; s.strict := strict; s.ms := ms;
		s.share := 500; s.retryMin := 60; s.retryMax := 3600; s.noNextSecs := 3600; s.lastRes := -1;
		RETURN s
	END New;

	PROCEDURE (s: Stapler) Start*, NEW;
	(** Запустить: первый шаг (запрос) сразу в вызове, дальше — по Services. Пост: lastRes — итог первого запроса. *)
	BEGIN
		IF ~s.running THEN s.running := TRUE; s.link := staplers; staplers := s END;
		s.Step
	END Start;

	PROCEDURE Start* (ctx: CryptoTLS.Context; issuer: X509.Certificate; strict: BOOLEAN; ms: INTEGER): Stapler;
	(** New и Start одним вызовом. *)
		VAR s: Stapler;
	BEGIN
		s := New(ctx, issuer, strict, ms); s.Start;
		RETURN s
	END Start;

BEGIN
	post := Post; get := Get; method := methodPost; clock := WallClock;
	CryptoTLS.ocspAia := ClientCheck
CLOSE
	WHILE staplers # NIL DO staplers.Stop END
END CryptoOcspFetch.
