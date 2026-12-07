MODULE AosTFLog;(** AUTHOR "TF"; PURPOSE "Log utility"; *)

        IMPORT (*CONV FROM KernelLog*)KernelLog:=
StdLog, Clock := CryptoAosClock, Files := CryptoAosFileStreams, AO := CryptoAosCompat;

        CONST
                Unknown* = 0;
                Information* = 1;
                Warning* = 2;
                Error* = 3;

        TYPE
                Log* = POINTER TO EXTENSIBLE RECORD
                        appName : ARRAY 64 OF SHORTCHAR;
                        logPos : AO.SIGNED32;
                        logLine : ARRAY 1024 OF SHORTCHAR;
                        kind : AO.SIGNED32;
                        locked : BOOLEAN;
                        disableLogToOut : BOOLEAN;
                        f : Files.File;
                        w : Files.Writer
                END;


        PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: Log) Init* (logName : ARRAY OF SHORTCHAR), NEW;

        BEGIN
                AO.COPY(logName, SELF.appName)
        END Init;

        PROCEDURE (SELF: Log) SetLogFile* (fn : ARRAY OF SHORTCHAR), NEW;
			VAR res : INTEGER;
        BEGIN

                IF SELF.f # NIL THEN
                        Files.Register(SELF.f );
                END;

                IF fn = "" THEN
                        SELF.f := NIL
                ELSE
                        SELF.f := Files.Old(fn);
                        IF SELF.f = NIL THEN
                                SELF.f := Files.New(fn)
                        END;
                        Files.OpenWriter(SELF.w, SELF.f, SELF.f.Length())
                END
        END SetLogFile;

        PROCEDURE (SELF: Log) SetLogToOut* (enabled : BOOLEAN), NEW;

        BEGIN

                SELF.disableLogToOut := ~enabled
        END SetLogToOut;

        PROCEDURE (SELF: Log) SetKind (kind : AO.SIGNED32), NEW;

        BEGIN

                SELF.kind := kind
        END SetKind;

        PROCEDURE (SELF: Log) InternalLn , NEW;

        BEGIN
                SELF.logPos := 0;
                SELF.kind := Unknown;
                IF ~SELF.disableLogToOut THEN

                        IF SELF.kind = Information THEN
                                KernelLog.String("[I] ")
                        END;
                        IF SELF.kind = Warning THEN
                                KernelLog.String("[W] ")
                        END;
                        IF SELF.kind = Error THEN
                                KernelLog.String("[E] ")
                        END;
                        KernelLog.String(LONG(SELF.appName));
                        KernelLog.String(" : ");
                        KernelLog.String(LONG(SELF.logLine));
						KernelLog.Ln

                END;
                SELF.logLine[0] := 0X;
                IF SELF.f # NIL THEN
                        SELF.w.Ln;
                        SELF.w.Update;
                        SELF.f.Update()
                END
        END InternalLn;

        PROCEDURE (SELF: Log) Ln* , NEW;

        BEGIN

                SELF.InternalLn
        END Ln;

        PROCEDURE (SELF: Log) Enter* , NEW;

        BEGIN
(*NOT SUPPORTED CONV: AWAIT (~ locked)*)
;
                SELF.locked := TRUE
        END Enter;

        PROCEDURE (SELF: Log) Exit* , NEW;

        BEGIN

                SELF.InternalLn;
                SELF.locked := FALSE
        END Exit;

        PROCEDURE (SELF: Log) InternalChar (x : SHORTCHAR), NEW;

        BEGIN
                IF SELF.logPos >= LEN(SELF.logLine) - 1 THEN
                        SELF.InternalLn
                END;
                SELF.logLine[SELF.logPos] := x;
                SELF.logLine[SELF.logPos + 1] := 0X;
                INC(SELF.logPos);
                IF SELF.f # NIL THEN
                        SELF.w.Char(x)
                END
        END InternalChar;

        PROCEDURE (SELF: Log) Char* (x : SHORTCHAR), NEW;

        BEGIN

                SELF.InternalChar(x)
        END Char;

        PROCEDURE (SELF: Log) InternalString* (VAR x : ARRAY OF SHORTCHAR), NEW;
                VAR
                        i: AO.SIGNED32;


        BEGIN
				i := 0;
                WHILE (i < LEN(x)) & (x[i] # 0X) DO
                        SELF.InternalChar(x[i]);
                        INC(i)
                END
        END InternalString;

        PROCEDURE (SELF: Log) String* (x : ARRAY OF SHORTCHAR), NEW;

        BEGIN

                SELF.InternalString(x)
        END String;

        PROCEDURE (SELF: Log) Hex* (x, w : AO.SIGNED32), NEW;
                VAR
                        i, j: AO.SIGNED32;
                        buf: ARRAY 10 OF SHORTCHAR;


        BEGIN
				i :=0; j := 0;
                IF w >= 0 THEN
                        j := 8
                ELSE
                        j := 2;
                        w := (-w)
                END;
                FOR i := j + 1 TO w DO
                        SELF.InternalChar(" ")
                END;
                FOR i := j - 1 TO 0 BY (-1) DO
                        buf[i] := (*WARN CONV CAST*)SHORT(CHR(x MOD 10H + 48));
                        IF buf[i] > "9" THEN
                                buf[i] := (*WARN CONV CAST*)SHORT(CHR(ORD(buf[i]) - 48 + 65 - 10))
                        END;
                        x := x DIV 10H
                END;
                buf[j] := 0X;
                SELF.InternalString(buf)
        END Hex;

        PROCEDURE (SELF: Log) Int* (x : AO.SIGNED64; w : AO.SIGNED32), NEW;
                VAR
                        i: AO.SIGNED32;
                        x0: AO.SIGNED64;
                        a: ARRAY 21 OF SHORTCHAR;


        BEGIN
				i :=0; x0 := 0;
                IF x < 0 THEN
                        IF x = MIN(AO.SIGNED64) THEN
                                DEC(w, 20);
                                WHILE w > 0 DO
                                        SELF.Char(" ");
                                        DEC(w)
                                END;
                                a := "-9223372036854775808";
                                SELF.InternalString(a);
                                RETURN
                        ELSE
                                DEC(w);
                                x0 := (-x)
                        END
                ELSE
                        x0 := x
                END;
                i := 0;
                REPEAT
                        a[i] := (*WARN CONV CAST*)SHORT(CHR(x0 MOD 10 + 30H));
                        x0 := x0 DIV 10;
                        INC(i)
                UNTIL x0 = 0;
                WHILE w > i DO
                        SELF.InternalChar(" ");
                        DEC(w)
                END;
                IF x < 0 THEN
                        SELF.InternalChar("-")
                END;
                REPEAT
                        DEC(i);
                        SELF.InternalChar(a[i])
                UNTIL i = 0
        END Int;

        PROCEDURE (SELF: Log) TimeStamp* , NEW;
                TYPE
                        TimeDate = RECORD
                                h, m, s, day, month, year : AO.SIGNED32
                        END;
                VAR
                        s: ARRAY 32 OF SHORTCHAR;
                        now: TimeDate;


                PROCEDURE LZ (v, len : AO.SIGNED32; VAR s : ARRAY OF SHORTCHAR; VAR pos : AO.SIGNED32);
                        VAR
                                i: AO.SIGNED32;


                BEGIN
                        FOR i := 1 TO len DO
                                s[pos + len - i] := (*WARN CONV CAST*)SHORT(CHR(ORD("0") + v MOD 10));
                                v := v DIV 10
                        END;
                        INC(pos, len)
                END LZ;

                PROCEDURE GetTime (VAR dt : TimeDate);

                BEGIN
                        Clock.Get(dt.h, dt.year);
                        dt.s := dt.h MOD 64;
                        dt.h := dt.h DIV 64;
                        dt.m := dt.h MOD 64;
                        dt.h := dt.h DIV 64;
                        dt.h := dt.h MOD 24;
                        dt.day := dt.year MOD 32;
                        dt.year := dt.year DIV 32;
                        dt.month := dt.year MOD 16;
                        dt.year := dt.year DIV 16;
                        INC(dt.year, 1900)
                END GetTime;

                PROCEDURE TimeDateToStr (dt : TimeDate; VAR s : ARRAY OF SHORTCHAR);
                        VAR
                                p: AO.SIGNED32;


                BEGIN
						p := 0;
                        LZ(dt.day, 2, s, p);
                        s[p] := ".";
                        INC(p);
                        LZ(dt.month, 2, s, p);
                        s[p] := ".";
                        INC(p);
                        LZ(dt.year, 2, s, p);
                        s[p] := " ";
                        INC(p);
                        LZ(dt.h, 2, s, p);
                        s[p] := ":";
                        INC(p);
                        LZ(dt.m, 2, s, p);
                        s[p] := ":";
                        INC(p);
                        LZ(dt.s, 2, s, p);
                        s[p] := 0X
                END TimeDateToStr;

        BEGIN
                GetTime(now);
                TimeDateToStr(now, s);
                SELF.InternalString(s);
                SELF.InternalChar(" ")
        END TimeStamp;

        PROCEDURE (SELF: Log) Close* , NEW;
			VAR res : INTEGER;
        BEGIN
                IF SELF.f # NIL THEN
                        Files.Register(SELF.f)
                END
        END Close;

END AosTFLog.
