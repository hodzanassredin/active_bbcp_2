MODULE HttpClient;(** AUTHOR "TF"; PURPOSE "HTTP 1.1 client"; *)

        IMPORT Streams := CryptoAosStreams, WebHTTP := HttpParser, TCP := CryptoAosTCP, Strings := CryptoAosStrings, Files := CryptoAosFileStreams, TFLog := AosTFLog, (*CONV FROM KernelLog*)
KernelLog := StdLog, AO := CryptoAosCompat, CommStreams, HttpStream, CryptoAosCommStreams;

        CONST
				Ok* = 0;
                ErrIllegalURL* = (-1);
                ErrNotConnected* = (-2);
                ErrIllegalResponse* = (-3);


        TYPE
                HTTPConnection* = POINTER TO EXTENSIBLE RECORD
                        protocol, host, referer, useragent, accept : ARRAY 128 OF SHORTCHAR;
                        port : AO.SIGNED32;
                        http11 : BOOLEAN;
                        s: CommStreams.Stream;
                        requestHeader* : WebHTTP.RequestHeader;
                        responseHeader- : WebHTTP.ResponseHeader;
						readerTimeoutSeconds : INTEGER;
                END;


        VAR
                log: TFLog.Log;

        PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: HTTPConnection) New* , NEW;

        BEGIN
                SELF.requestHeader.referer := "";
                SELF.requestHeader.useragent := "BimBrowser (BimbOS 2004)";
				SELF.readerTimeoutSeconds := 10;
        END New;

        PROCEDURE (SELF: HTTPConnection) SetTimeout*(timeoutSeconds : INTEGER) , NEW;
        BEGIN
                SELF.readerTimeoutSeconds := timeoutSeconds;
        END SetTimeout;

        PROCEDURE (SELF: HTTPConnection) Open , NEW;
                VAR
                        res: INTEGER;
        BEGIN
                IF (SELF.s # NIL) & (SELF.s.IsConnected()) THEN
                        RETURN
                END;
                SELF.s := HttpStream.NewStream(SELF.protocol, SELF.host, SELF.port, res);
        END Open;

        PROCEDURE (SELF: HTTPConnection) Close* , NEW;

        BEGIN
                IF SELF.s # NIL THEN
                        SELF.s.Close;
                        SELF.s := NIL
                END
        END Close;

        PROCEDURE (SELF: HTTPConnection) Get* (IN url : ARRAY OF SHORTCHAR; http11 : BOOLEAN; VAR out : Streams.Reader; VAR res : INTEGER), NEW;
                VAR
                        w: Streams.Writer;
                        r: Streams.Reader;
                        x: WebHTTP.AdditionalField;
                        protocol, host: ARRAY 128 OF SHORTCHAR;
                        path: ARRAY 2048 OF SHORTCHAR;
                        port: AO.SIGNED32;
                        dechunk: WebHTTP.ChunkedInStream;
                        lin: WebHTTP.LimitedInStream;


        BEGIN
                SELF.requestHeader.maj := 1;
                IF http11 THEN
                        SELF.requestHeader.min := 1
                ELSE
                        SELF.requestHeader.min := 0
                END;
                IF WebHTTP.SplitHTTPAdr(url, protocol, host, path, port) THEN
                        IF (host # SELF.host) OR (port # SELF.port) THEN
                                SELF.Close
                        END;
						SELF.protocol := protocol$;
                        AO.COPY(host, SELF.host);
                        SELF.port := port;
                        IF path = "" THEN
                                path := "/"
                        END;
                        SELF.Open;
                        IF SELF.s = NIL THEN
                                res := ErrNotConnected;
                                RETURN
                        END;
                        CryptoAosCommStreams.OpenWriter(w, SELF.s, 0);
						CryptoAosCommStreams.OpenReader(r, SELF.s, 0, SELF.readerTimeoutSeconds);
                        WebHTTP.WriteRequestLine(w, SELF.requestHeader.maj, SELF.requestHeader.min, WebHTTP.GetM, path, host);
                        IF SELF.requestHeader.referer # "" THEN
                                w.String("Referer: ");
                                w.String(SELF.requestHeader.referer);
                                w.Ln()
                        END;
                        IF SELF.requestHeader.useragent # "" THEN
                                w.String("User-Agent: ");
                                w.String(SELF.requestHeader.useragent);
                                w.Ln()
                        END;
                        IF SELF.requestHeader.accept # "" THEN
                                w.String("Accept: ");
                                w.String(SELF.requestHeader.accept);
                                w.Ln()
                        END;
                        x := SELF.requestHeader.additionalFields;
                        WHILE x # NIL DO
                                w.String(x.key);
                                w.Char(" ");
                                w.String(x.value);
                                w.Ln();
                                x := x.next
                        END;
                        w.Ln();
                        w.Update();
                        WebHTTP.ParseReply(r, SELF.responseHeader, res, log);


                        IF (Strings.Pos("hunked", SELF.responseHeader.transferencoding) > 0) THEN
                        	    NEW(dechunk);dechunk.Init( r, out)
	                    ELSIF SELF.responseHeader.contentlength >= 0 THEN
    	                        NEW(lin); lin.Init( r, out, SELF.responseHeader.contentlength)
        	            ELSE
            	                out := r
                	    END;
						res := Ok;
                ELSE
                        res := ErrIllegalURL
                END
        END Get;


        PROCEDURE (SELF: HTTPConnection) Head* (IN url : ARRAY OF SHORTCHAR; http11 : BOOLEAN; VAR res : INTEGER), NEW;
                VAR
                        w: Streams.Writer;
                        r: Streams.Reader;
                        x: WebHTTP.AdditionalField;
                        protocol,host: ARRAY 128 OF SHORTCHAR;
                        path: ARRAY 2048 OF SHORTCHAR;
                        port: AO.SIGNED32;
                        dechunk: WebHTTP.ChunkedInStream;
                        lin: WebHTTP.LimitedInStream;


        BEGIN
                SELF.requestHeader.maj := 1;
                IF http11 THEN
                        SELF.requestHeader.min := 1
                ELSE
                        SELF.requestHeader.min := 0
                END;
                IF WebHTTP.SplitHTTPAdr(url, protocol, host, path, port) THEN
                        IF (host # SELF.host) OR (port # SELF.port) THEN
                                SELF.Close
                        END;
						SELF.protocol := protocol$;
                        AO.COPY(host, SELF.host);
                        SELF.port := port;
                        IF path = "" THEN
                                path := "/"
                        END;
                        SELF.Open;
                        IF SELF.s = NIL THEN
                                res := ErrNotConnected;
                                RETURN
                        END;
                        CryptoAosCommStreams.OpenWriter(w, SELF.s, 0);
						CryptoAosCommStreams.OpenReader(r, SELF.s, 0, SELF.readerTimeoutSeconds);
                        WebHTTP.WriteRequestLine(w, SELF.requestHeader.maj, SELF.requestHeader.min, WebHTTP.HeadM, path, host);
                        IF SELF.requestHeader.referer # "" THEN
                                w.String("Referer: ");
                                w.String(SELF.requestHeader.referer);
                                w.Ln()
                        END;
                        IF SELF.requestHeader.useragent # "" THEN
                                w.String("User-Agent: ");
                                w.String(SELF.requestHeader.useragent);
                                w.Ln()
                        END;
                        IF SELF.requestHeader.accept # "" THEN
                                w.String("Accept: ");
                                w.String(SELF.requestHeader.accept);
                                w.Ln()
                        END;
                        x := SELF.requestHeader.additionalFields;
                        WHILE x # NIL DO
                                w.String(x.key);
                                w.Char(" ");
                                w.String(x.value);
                                w.Ln();
                                x := x.next
                        END;
                        w.Ln();
                        w.Update();
                        WebHTTP.ParseReply(r, SELF.responseHeader, res, log);
                        res := 0;
                        x := SELF.responseHeader.additionalFields;
                        WHILE x # NIL DO
                                x := x.next
                        END
                ELSE
                        res := ErrIllegalURL
                END
        END Head;

        PROCEDURE (SELF: HTTPConnection) Post* (IN url : ARRAY OF SHORTCHAR; IN headervars : ARRAY OF SHORTCHAR; MIME : ARRAY OF SHORTCHAR; body : Streams.Reader; length : AO.SIZE; VAR out : Streams.Reader; VAR res : INTEGER), NEW;
                VAR
                        w: Streams.Writer;
                        r: Streams.Reader;
                        x: WebHTTP.AdditionalField;
                        protocol, host: ARRAY 128 OF SHORTCHAR;
                        path: ARRAY 2048 OF SHORTCHAR;
                        buf: ARRAY 1024 OF SHORTCHAR;
                        port: AO.SIGNED32;
                        dechunk: WebHTTP.ChunkedInStream;
                        lin: WebHTTP.LimitedInStream;
                        len: ARRAY 16 OF SHORTCHAR;
                        l: AO.SIZE;


        BEGIN
                SELF.requestHeader.maj := 1;
                IF TRUE THEN
                        SELF.requestHeader.min := 1
                ELSE
                        SELF.requestHeader.min := 0
                END;
                IF WebHTTP.SplitHTTPAdr(url, protocol, host, path, port) THEN
                        IF (host # SELF.host) OR (port # SELF.port) THEN
                                SELF.Close
                        END;
						SELF.protocol := protocol$;
                        AO.COPY(host, SELF.host);
                        SELF.port := port;
                        IF path = "" THEN
                                path := "/"
                        END;
                        IF Strings.Length(headervars) > 0 THEN
                                Strings.AppendChar(path, "?");
                                Strings.Append(path, headervars)
                        END;
                        SELF.Open;
                        IF SELF.s = NIL THEN
                                res := ErrNotConnected;
                                RETURN
                        END;
                        CryptoAosCommStreams.OpenWriter(w, SELF.s, 0);
						CryptoAosCommStreams.OpenReader(r, SELF.s, 0, SELF.readerTimeoutSeconds);
                        WebHTTP.WriteRequestLine(w, SELF.requestHeader.maj, SELF.requestHeader.min, WebHTTP.PostM, path, host);
                        IF SELF.requestHeader.referer # "" THEN
                                w.String("Referer: ");
                                w.String(SELF.requestHeader.referer);
                                w.Ln()
                        END;
                        IF SELF.requestHeader.useragent # "" THEN
                                w.String("User-Agent: ");
                                w.String(SELF.requestHeader.useragent);
                                w.Ln()
                        END;
                        IF SELF.requestHeader.accept # "" THEN
                                w.String("Accept: ");
                                w.String(SELF.requestHeader.accept);
                                w.Ln()
                        END;
                        WebHTTP.SetAdditionalFieldValue(SELF.requestHeader.additionalFields, "Content-Type", MIME);
                        IF length > 0 THEN
                                Strings.IntToStr(length, len);
                                WebHTTP.SetAdditionalFieldValue(SELF.requestHeader.additionalFields, "Content-Length", len)
                        ELSE
                                HALT(30)
                        END;
                        x := SELF.requestHeader.additionalFields;
                        WHILE x # NIL DO
                                w.String(x.key);
                                w.String(": ");
                                w.String(x.value);
                                w.Ln();
                                x := x.next
                        END;
                        w.Ln();
                        WHILE length > 0 DO
                                body.Bytes(buf, 0, MIN(LEN(buf), length), l);
                                w.Bytes(buf, 0, l);
                                DEC(length, l)
                        END;
                        w.Update();
                        WebHTTP.ParseReply(r, SELF.responseHeader, res, log);
                        IF (Strings.Pos("hunked", SELF.responseHeader.transferencoding) > 0) THEN
                                NEW(dechunk); dechunk.Init(r, out)
                        ELSIF SELF.responseHeader.contentlength >= 0 THEN
                                NEW(lin); lin.Init(r, out, SELF.responseHeader.contentlength)
                        ELSE
                                out := r
                        END;
                        WebHTTP.LogResponseHeader(log, SELF.responseHeader);
                        res := Ok;
                        x := SELF.responseHeader.additionalFields;
                        WHILE x # NIL DO
                                x := x.next
                        END
                ELSE
                        res := ErrIllegalURL
                END
        END Post;

        PROCEDURE CleanUp ;

        BEGIN
                log.Close
        END CleanUp;

        PROCEDURE Test* ;
                VAR
                        h: HTTPConnection;
                        r: Streams.Reader;
                        res: INTEGER;


        BEGIN
                NEW(h);
                h.Get("http://www.bimbodot.org", TRUE, r, res);
                KernelLog.String("res= ");
                KernelLog.Int(res);
                KernelLog.Ln;
                WHILE r.res = 0 DO
                        KernelLog.Char(r.Get())
                END;
                KernelLog.String("Loop finished");
                h.Close
        END Test;

        PROCEDURE Test2* ;
                VAR
                        h: HTTPConnection;
                        r: Streams.Reader;
                        res: INTEGER;
                        f: Files.File;
                        fr: Files.Reader;


        BEGIN
                NEW(h);h.New();
                f := Files.Old("test.txt");
                Files.OpenReader(fr, f, 0);
                h.Post("http://127.0.0.1/Trap", "sender=myself&receiver=you", "text/plain", fr, SHORT(f.Length()), r, res);
                KernelLog.String("res= ");
                KernelLog.Int(res);
                KernelLog.Ln;
                WHILE r.res = 0 DO
                        KernelLog.Char(r.Get())
                END;
                KernelLog.String("Loop finished");
                h.Close
        END Test2;

        PROCEDURE TestGoogle* ;
                VAR
                        h: HTTPConnection;
                        r: Streams.Reader;
                        res: INTEGER;


        BEGIN
                NEW(h);h.New();
                h.requestHeader.useragent := "Mozilla/5.0";
                h.Get("http://www.google.ch", TRUE, r, res);
                KernelLog.String("res= ");
                KernelLog.Int(res);
                KernelLog.Ln;
                WHILE r.res = 0 DO
                        KernelLog.Char(r.Get())
                END;
                KernelLog.String("Loop finished");
                h.Close
        END TestGoogle;

BEGIN
        NEW(log); log.Init("HTTP Client");
        log.SetLogToOut(TRUE);

CLOSE
	CleanUp
END HttpClient.

HttpClient.Test ~
HttpClient.TestGoogle ~