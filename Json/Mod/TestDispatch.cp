MODULE JsonTestDispatch;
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

(* Tests the JsonApi dispatcher fallback. This module deliberately does NOT
 * import JsonC/JsonLib, so it loads even when the shared libraries are absent. *)

IMPORT StdLog, Files, JsonApi, SYSTEM;

VAR jsonBuf: ARRAY 200000 OF SHORTCHAR;
    jsonLen: INTEGER;

PROCEDURE Run*;
VAR loc: Files.Locator; f: Files.File; r: Files.Reader;
    bytes: ARRAY 200000 OF BYTE; i, res: INTEGER; base: SYSTEM.ADDRESS; name: ARRAY 16 OF CHAR;
BEGIN
    loc := Files.dir.This("");
    f := Files.dir.Old(loc, "large.json", FALSE);
    IF f = NIL THEN StdLog.String("large.json not found"); StdLog.Ln; RETURN END;
    r := f.NewReader(NIL);
    r.ReadBytes(bytes, 0, 200000);
    f.Close;
    FOR i := 0 TO r.Pos() - 1 DO jsonBuf[i] := SHORT(CHR(bytes[i])) END;
    jsonLen := r.Pos();
    base := SYSTEM.ADR(jsonBuf[0]);
    res := JsonApi.Validate(base, jsonLen);
    JsonApi.ImplName(name);
    StdLog.String("Dispatch impl: "); StdLog.String(name);
    StdLog.String("  res: "); StdLog.Int(res); StdLog.Ln
END Run;

BEGIN
END JsonTestDispatch.
