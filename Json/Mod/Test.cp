MODULE JsonTest;
(**
	project	= "BlackBox 2.0, new module"
	organization	= "BlackBox Cross-Platform Team"
	contributors	= "BlackBox Cross-Platform Team"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "The 2-Clause BSD License"
	changes	= ""
	issues	= ""

**)

IMPORT StdLog, Files, JsonApi, JsonNative, JsonBase, SYSTEM;

VAR jsonBuf: ARRAY 200000 OF SHORTCHAR;
    jsonLen: INTEGER;
    records: ARRAY 2000 OF JsonBase.UserRec;

PROCEDURE LoadFile (fname: Files.Name): BOOLEAN;
VAR loc: Files.Locator; f: Files.File; r: Files.Reader;
    bytes: ARRAY 200000 OF BYTE; i: INTEGER;
BEGIN
    loc := Files.dir.This("");
    f := Files.dir.Old(loc, fname, FALSE);
    IF f = NIL THEN RETURN FALSE END;
    r := f.NewReader(NIL);
    r.ReadBytes(bytes, 0, 200000);
    f.Close;
    FOR i := 0 TO r.Pos() - 1 DO jsonBuf[i] := SHORT(CHR(bytes[i])) END;
    jsonLen := r.Pos();
    RETURN TRUE
END LoadFile;

PROCEDURE TestString*;
VAR s: ARRAY 64 OF SHORTCHAR; i, res: INTEGER; base: SYSTEM.ADDRESS; name: ARRAY 16 OF CHAR;
BEGIN
    s := '{"a":1}';
    FOR i := 0 TO 6 DO jsonBuf[i] := s[i] END;
    jsonLen := 7;
    base := SYSTEM.ADR(jsonBuf[0]);
    res := JsonApi.Validate(base, jsonLen);
    JsonApi.ImplName(name);
    StdLog.String("String validate: "); StdLog.Int(res);
    StdLog.String(" impl="); StdLog.String(name); StdLog.Ln
END TestString;

PROCEDURE TestNative*;
VAR res, sum, n, i: INTEGER; base, recAdr: SYSTEM.ADDRESS;
BEGIN
    IF ~LoadFile("large.json") THEN StdLog.String("file not found"); StdLog.Ln; RETURN END;
    base := SYSTEM.ADR(jsonBuf[0]);
    res := JsonApi.Validate(base, jsonLen);
    StdLog.String("Native validate large: "); StdLog.Int(res); StdLog.Ln;
    sum := JsonNative.SumScores(base, jsonLen);
    StdLog.String("Native sum scores: "); StdLog.Int(sum); StdLog.Ln;
    recAdr := SYSTEM.ADR(records[0]);
    n := JsonNative.ExtractUsers(base, jsonLen, recAdr, 2000);
    StdLog.String("Native extract n="); StdLog.Int(n); StdLog.Ln;
    sum := 0;
    IF n > 0 THEN
        FOR i := 0 TO n - 1 DO INC(sum, records[i].score) END
    END;
    StdLog.String("Native extract sum="); StdLog.Int(sum); StdLog.Ln
END TestNative;

PROCEDURE TestC*;
VAR res, sum, n, i: INTEGER; base, recAdr: SYSTEM.ADDRESS;
BEGIN
    IF ~LoadFile("large.json") THEN StdLog.String("file not found"); StdLog.Ln; RETURN END;
    base := SYSTEM.ADR(jsonBuf[0]);
    res := JsonApi.Validate(base, jsonLen);
    StdLog.String("C validate: "); StdLog.Int(res); StdLog.Ln;
    sum := JsonApi.SumScores(base, jsonLen);
    StdLog.String("C sum scores: "); StdLog.Int(sum); StdLog.Ln;
    recAdr := SYSTEM.ADR(records[0]);
    n := JsonApi.ExtractUsers(base, jsonLen, recAdr, 2000);
    StdLog.String("C extract n="); StdLog.Int(n); StdLog.Ln;
    sum := 0;
    IF n > 0 THEN
        FOR i := 0 TO n - 1 DO INC(sum, records[i].score) END
    END;
    StdLog.String("C extract sum="); StdLog.Int(sum); StdLog.Ln
END TestC;

BEGIN
END JsonTest.
