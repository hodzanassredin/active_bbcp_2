MODULE WebStatic;
(** Статические файлы для WebServer: GET и HEAD, Range (один диапазон), ETag,
	If-None-Match, If-Modified-Since, Last-Modified, Content-Type по расширению,
	индексный файл каталога. Путь нормализуется: «..», NUL и обратная косая —
	403, процентное кодирование разбирается. Тело отдаётся кусками по мере того,
	как сокет принимает (WebServer.Source), файл читается read(2) без загрузки
	целиком. *)

	IMPORT S := SYSTEM, WebServer, WebHttp, Libc := LinLibc;

	CONST
		maxPath = 1024;

	TYPE
		Handler* = POINTER TO RECORD (WebServer.Handler)
			root: ARRAY maxPath OF SHORTCHAR;
			prefixLen: INTEGER;		(* сколько знаков пути маршрута срезать *)
			index: ARRAY 64 OF SHORTCHAR
		END;

		FileSource = POINTER TO RECORD (WebServer.Source)
			fd: INTEGER
		END;

	PROCEDURE (s: FileSource) Fill* (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
		VAR r: LONGINT;
	BEGIN
		r := Libc.read(s.fd, S.ADR(x[beg]), max);
		IF r > 0 THEN n := SHORT(r); eof := FALSE ELSE n := 0; eof := TRUE END
	END Fill;

	PROCEDURE (s: FileSource) Release*;
		VAR res: INTEGER;
	BEGIN
		IF s.fd >= 0 THEN res := Libc.close(s.fd); s.fd := -1 END
	END Release;

	(** Корень файлов; prefix — часть пути маршрута, которую не искать в файловой системе
		(маршрут «/static/» → prefix «/static»). *)
	PROCEDURE New* (IN root, prefix: ARRAY OF SHORTCHAR): Handler;
		VAR h: Handler; n: INTEGER;
	BEGIN
		NEW(h); h.root := root$; h.index := "index.html";
		n := 0; WHILE prefix[n] # 0X DO INC(n) END;
		h.prefixLen := n;
		n := LEN(h.root$);
		WHILE (n > 1) & (h.root[n - 1] = "/") DO DEC(n); h.root[n] := 0X END;
		RETURN h
	END New;

	PROCEDURE Hex (c: INTEGER): INTEGER;
	BEGIN
		IF (c >= 48) & (c <= 57) THEN RETURN c - 48
		ELSIF (c >= 97) & (c <= 102) THEN RETURN c - 87
		ELSIF (c >= 65) & (c <= 70) THEN RETURN c - 55 END;
		RETURN -1
	END Hex;

	PROCEDURE MimeOf (IN p: ARRAY OF SHORTCHAR; OUT t: ARRAY OF SHORTCHAR);
		VAR i, dot, n: INTEGER; e: ARRAY 8 OF SHORTCHAR;
	BEGIN
		n := LEN(p$); dot := -1; i := n;
		WHILE (i > 0) & (dot < 0) & (p[i - 1] # "/") DO DEC(i); IF p[i] = "." THEN dot := i END END;
		e := "";
		IF (dot >= 0) & (n - dot - 1 < 8) THEN
			FOR i := dot + 1 TO n - 1 DO
				IF (p[i] >= "A") & (p[i] <= "Z") THEN e[i - dot - 1] := SHORT(CHR(ORD(p[i]) + 32)) ELSE e[i - dot - 1] := p[i] END
			END;
			e[n - dot - 1] := 0X
		END;
		IF (e = "html") OR (e = "htm") THEN t := "text/html; charset=utf-8"
		ELSIF e = "css" THEN t := "text/css; charset=utf-8"
		ELSIF e = "js" THEN t := "text/javascript; charset=utf-8"
		ELSIF e = "json" THEN t := "application/json"
		ELSIF e = "txt" THEN t := "text/plain; charset=utf-8"
		ELSIF e = "png" THEN t := "image/png"
		ELSIF (e = "jpg") OR (e = "jpeg") THEN t := "image/jpeg"
		ELSIF e = "gif" THEN t := "image/gif"
		ELSIF e = "svg" THEN t := "image/svg+xml"
		ELSIF e = "ico" THEN t := "image/x-icon"
		ELSIF e = "wasm" THEN t := "application/wasm"
		ELSIF e = "pdf" THEN t := "application/pdf"
		ELSIF e = "xml" THEN t := "application/xml"
		ELSE t := "application/octet-stream" END
	END MimeOf;

	PROCEDURE Num (v: LONGINT; VAR s: ARRAY OF SHORTCHAR; VAR n: INTEGER);
		(* дописать десятичное число в s[n...], s завершается 0X *)
		VAR t: ARRAY 24 OF SHORTCHAR; k, i: INTEGER;
	BEGIN
		k := 0;
		REPEAT t[k] := SHORT(CHR(48 + SHORT(v MOD 10))); v := v DIV 10; INC(k) UNTIL v = 0;
		FOR i := k - 1 TO 0 BY -1 DO s[n] := t[i]; INC(n) END;
		s[n] := 0X
	END Num;

	PROCEDURE Cat (VAR s: ARRAY OF SHORTCHAR; VAR n: INTEGER; IN a: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE a[i] # 0X DO s[n] := a[i]; INC(n); INC(i) END;
		s[n] := 0X
	END Cat;

	PROCEDURE ParseRange (c: WebServer.Conn; size: LONGINT; OUT start, last: LONGINT; OUT kind: INTEGER);
		(* Range: bytes=a-b | a- | -n. kind: 0 — нет/не наш, 1 — диапазон, 2 — невыполним *)
		VAR b, l, i, e: INTEGER; w: WebServer.Work; v1, v2: LONGINT; have1, have2: BOOLEAN;
	BEGIN
		kind := 0; start := 0; last := size - 1;
		IF ~c.HeaderValue("range", b, l) THEN RETURN END;
		w := c.w;
		IF (l < 6) OR ~WebHttp.NameIs(w.in^, b, 6, "bytes=") THEN RETURN END;
		i := b + 6; e := b + l;
		v1 := 0; v2 := 0; have1 := FALSE; have2 := FALSE;
		WHILE (i < e) & (w.in[i] >= 48) & (w.in[i] <= 57) DO v1 := v1 * 10 + (w.in[i] - 48); have1 := TRUE; INC(i) END;
		IF (i >= e) OR (w.in[i] # 45) THEN RETURN END;
		INC(i);
		WHILE (i < e) & (w.in[i] >= 48) & (w.in[i] <= 57) DO v2 := v2 * 10 + (w.in[i] - 48); have2 := TRUE; INC(i) END;
		IF i < e THEN RETURN END;	(* несколько диапазонов или мусор: отдаём файл целиком *)
		IF have1 THEN
			start := v1;
			IF have2 THEN last := v2 END;
			IF last >= size THEN last := size - 1 END;
			IF (start >= size) OR (start > last) THEN kind := 2 ELSE kind := 1 END
		ELSIF have2 THEN
			IF v2 = 0 THEN kind := 2
			ELSE
				IF v2 > size THEN v2 := size END;
				start := size - v2; last := size - 1; kind := 1
			END
		END
	END ParseRange;

	PROCEDURE (h: Handler) Serve* (c: WebServer.Conn);
		VAR w: WebServer.Work; req: WebHttp.Request; path: ARRAY maxPath OF SHORTCHAR;
			i, n, hv, hi, bt, ln, d: INTEGER; ch: INTEGER; st: Libc.stat_t; res: INTEGER; fd: INTEGER;
			src: FileSource; size, start, last: LONGINT; kind: INTEGER; mtime: LONGINT;
			mime, date: ARRAY 40 OF SHORTCHAR; etag, hdr: ARRAY 96 OF SHORTCHAR; hn: INTEGER;
			empty: ARRAY 1 OF BYTE; mode: INTEGER; segStart: INTEGER;
	BEGIN
		w := c.w; req := w.req;
		IF (req.method # WebHttp.mGet) & (req.method # WebHttp.mHead) THEN
			c.AddHeader("Allow", "GET, HEAD");
			c.ReplyStr(405, "text/plain", "Method Not Allowed"); RETURN
		END;
		(* путь: срезать префикс маршрута, разобрать %XX, отвергнуть «..» и NUL *)
		n := 0; i := req.uriBeg + h.prefixLen;
		WHILE n < LEN(h.root$) DO path[n] := h.root[n]; INC(n) END;
		segStart := n;
		WHILE i < req.uriBeg + req.pathLen DO
			ch := w.in[i] MOD 256;
			IF ch = 37 THEN
				IF i + 2 >= req.uriBeg + req.pathLen THEN c.ReplyStr(400, "text/plain", "Bad Request"); RETURN END;
				hv := Hex(w.in[i + 1] MOD 256); hi := Hex(w.in[i + 2] MOD 256);
				IF (hv < 0) OR (hi < 0) THEN c.ReplyStr(400, "text/plain", "Bad Request"); RETURN END;
				ch := hv * 16 + hi; INC(i, 2)
			END;
			IF (ch = 0) OR (ch = 92) THEN c.ReplyStr(403, "text/plain", "Forbidden"); RETURN END;
			IF n >= maxPath - 2 THEN c.ReplyStr(414, "text/plain", "URI Too Long"); RETURN END;
			path[n] := SHORT(CHR(ch)); INC(n); INC(i)
		END;
		path[n] := 0X;
		(* «..» как сегмент *)
		i := segStart;
		WHILE i < n DO
			IF (path[i] = "/") & (i + 2 < n + 1) & (path[i + 1] = ".") & (path[i + 2] = ".") & ((i + 3 >= n) OR (path[i + 3] = "/")) THEN
				c.ReplyStr(403, "text/plain", "Forbidden"); RETURN
			END;
			INC(i)
		END;
		res := Libc.stat(S.VAL(Libc.PtrSTR, S.ADR(path)), st);
		IF res # 0 THEN c.ReplyStr(404, "text/plain", "Not Found"); RETURN END;
		mode := S.VAL(INTEGER, st.st_mode) MOD 65536;
		IF mode DIV 4096 MOD 16 = 4 THEN
			IF (n > 0) & (path[n - 1] # "/") THEN path[n] := "/"; INC(n) END;
			i := 0; WHILE h.index[i] # 0X DO path[n] := h.index[i]; INC(n); INC(i) END;
			path[n] := 0X;
			res := Libc.stat(S.VAL(Libc.PtrSTR, S.ADR(path)), st);
			IF res # 0 THEN c.ReplyStr(404, "text/plain", "Not Found"); RETURN END;
			mode := S.VAL(INTEGER, st.st_mode) MOD 65536
		END;
		IF mode DIV 4096 MOD 16 # 8 THEN c.ReplyStr(404, "text/plain", "Not Found"); RETURN END;
		size := st.st_size; mtime := st.st_mtim.tv_sec;
		(* валидаторы *)
		hn := 0; etag := 'W/"';
		hn := 3; Num(size, etag, hn); etag[hn] := "-"; INC(hn); Num(mtime, etag, hn); etag[hn] := '"'; etag[hn + 1] := 0X;
		WebHttp.FormatDate(mtime, date);
		c.AddHeader("ETag", etag); c.AddHeader("Last-Modified", date); c.AddHeader("Accept-Ranges", "bytes");
		IF c.HeaderValue("if-none-match", bt, ln) THEN
			IF WebHttp.NameIsExact(w.in^, bt, ln, etag) OR WebHttp.NameIsExact(w.in^, bt, ln, "*") THEN
				c.Reply(304, "", empty, 0); RETURN
			END
		ELSIF c.HeaderValue("if-modified-since", bt, ln) THEN
			IF WebHttp.NameIsExact(w.in^, bt, ln, date) THEN c.Reply(304, "", empty, 0); RETURN END
		END;
		MimeOf(path, mime);
		ParseRange(c, size, start, last, kind);
		IF kind = 2 THEN
			hdr := "bytes */"; hn := 8; Num(size, hdr, hn);
			c.AddHeader("Content-Range", hdr);
			c.Reply(416, "text/plain", empty, 0); RETURN
		END;
		IF req.method = WebHttp.mHead THEN
			IF kind = 1 THEN
				hdr := "bytes "; hn := 6; Num(start, hdr, hn); hdr[hn] := "-"; INC(hn); Num(last, hdr, hn);
				hdr[hn] := "/"; INC(hn); Num(size, hdr, hn);
				c.AddHeader("Content-Range", hdr);
				c.ReplySource(206, mime, last - start + 1, NIL)
			ELSE c.ReplySource(200, mime, size, NIL) END;
			RETURN
		END;
		fd := Libc.open(S.VAL(Libc.PtrSTR, S.ADR(path)), Libc.O_RDONLY, S.VAL(Libc.mode_t, 0));
		IF fd < 0 THEN c.ReplyStr(403, "text/plain", "Forbidden"); RETURN END;
		NEW(src); src.fd := fd;
		IF kind = 1 THEN
			IF Libc.lseek64(fd, start, 0) < 0 THEN res := Libc.close(fd); c.ReplyStr(500, "text/plain", "Internal Server Error"); RETURN END;
			hdr := "bytes "; hn := 6; Num(start, hdr, hn); hdr[hn] := "-"; INC(hn); Num(last, hdr, hn);
			hdr[hn] := "/"; INC(hn); Num(size, hdr, hn);
			c.AddHeader("Content-Range", hdr);
			c.ReplySource(206, mime, last - start + 1, src)
		ELSE
			c.ReplySource(200, mime, size, src)
		END
	END Serve;

END WebStatic.
