MODULE JsonBench;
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

IMPORT StdLog, Services, Files, JsonApi, JsonBase, JsonLib, SYSTEM;

CONST iterations = 10000;
      maxRecords = 2000;

VAR jsonBuf: ARRAY 200000 OF SHORTCHAR;
    jsonLen: INTEGER;
    bytes: ARRAY 200000 OF BYTE;
    records: ARRAY maxRecords OF JsonBase.UserRec;

PROCEDURE LoadJSON;
VAR loc: Files.Locator; fname: Files.Name; f: Files.File; r: Files.Reader; i: INTEGER;
BEGIN
    loc := Files.dir.This("");
    fname := "large.json";
    f := Files.dir.Old(loc, fname, FALSE);
    IF f = NIL THEN StdLog.String("large.json not found"); StdLog.Ln; jsonLen := 0; RETURN END;
    r := f.NewReader(NIL);
    r.ReadBytes(bytes, 0, 200000);
    f.Close;
    FOR i := 0 TO r.Pos() - 1 DO jsonBuf[i] := SHORT(CHR(bytes[i])) END;
    jsonLen := r.Pos();
    StdLog.String("Loaded: "); StdLog.Int(jsonLen); StdLog.String(" bytes"); StdLog.Ln
END LoadJSON;

PROCEDURE BenchApiValidate*;
VAR i: INTEGER; start: LONGINT; res: INTEGER; base: INTEGER;
BEGIN
    base := SYSTEM.ADR(jsonBuf[0]);
    start := Services.Ticks();
    FOR i := 1 TO iterations DO
        res := JsonApi.Validate(base, jsonLen)
    END;
    StdLog.String("Api validate:    "); StdLog.Int(Services.Ticks() - start);
    StdLog.String(" ticks  res="); StdLog.Int(res); StdLog.Ln
END BenchApiValidate;

PROCEDURE BenchApiExtract*;
VAR i, n, recAdr, j: INTEGER; start: LONGINT; sum: INTEGER; base: INTEGER;
BEGIN
    base := SYSTEM.ADR(jsonBuf[0]);
    recAdr := SYSTEM.ADR(records[0]);
    start := Services.Ticks();
    FOR i := 1 TO iterations DO
        n := JsonApi.ExtractUsers(base, jsonLen, recAdr, maxRecords);
        sum := 0;
        IF n > 0 THEN
            FOR j := 0 TO n - 1 DO INC(sum, records[j].score) END
        END
    END;
    StdLog.String("Api extract+sum: "); StdLog.Int(Services.Ticks() - start);
    StdLog.String(" ticks  n="); StdLog.Int(n); StdLog.String(" sum="); StdLog.Int(sum); StdLog.Ln
END BenchApiExtract;

PROCEDURE BenchLibValidate*;
VAR i: INTEGER; start: LONGINT; res: INTEGER;
BEGIN
    start := Services.Ticks();
    FOR i := 1 TO iterations DO
        res := JsonLib.Validate(jsonBuf, jsonLen)
    END;
    StdLog.String("Lib validate:    "); StdLog.Int(Services.Ticks() - start);
    StdLog.String(" ticks  res="); StdLog.Int(res); StdLog.Ln
END BenchLibValidate;

PROCEDURE BenchLibSum*;
VAR i: INTEGER; start: LONGINT; sum: INTEGER;
BEGIN
    start := Services.Ticks();
    FOR i := 1 TO iterations DO
        sum := JsonLib.SumScores(jsonBuf, jsonLen)
    END;
    StdLog.String("Lib sum:         "); StdLog.Int(Services.Ticks() - start);
    StdLog.String(" ticks  sum="); StdLog.Int(sum); StdLog.Ln
END BenchLibSum;

PROCEDURE Run*;
VAR name: ARRAY 16 OF CHAR;
BEGIN
    LoadJSON;
    IF jsonLen = 0 THEN RETURN END;
    JsonApi.ImplName(name);
    StdLog.String("Iterations: "); StdLog.Int(iterations); StdLog.Ln;
    StdLog.String("Impl: "); StdLog.String(name); StdLog.Ln;
    BenchApiValidate;
    BenchApiExtract;
    BenchLibValidate;
    BenchLibSum
END Run;

BEGIN
END JsonBench.
