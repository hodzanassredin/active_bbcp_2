MODULE JsonExamples;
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

(* Usage examples for the Json subsystem. Run from the interpreter:
 *   echo 'JsonExamples.ValidateString'  | ./run-BlackBoxInterp
 *   echo 'JsonExamples.ValidateFile'    | ./run-BlackBoxInterp
 *   echo 'JsonExamples.SumScores'       | ./run-BlackBoxInterp
 *   echo 'JsonExamples.ExtractUsers'    | ./run-BlackBoxInterp
 *   echo 'JsonExamples.FillPerson'      | ./run-BlackBoxInterp
 *   echo 'JsonExamples.DomBench'        | ./run-BlackBoxInterp
 *)

IMPORT StdLog, Files, Services, Meta, Strings, JsonApi, JsonBase, JsonDom, JsonWrite, SYSTEM;

VAR jsonBuf: ARRAY 200000 OF SHORTCHAR;
    jsonLen: INTEGER;

TYPE
    Person* = POINTER TO RECORD
        name*: ARRAY 64 OF CHAR;
        age*: INTEGER;
        score*: REAL;
        active*: BOOLEAN
    END;

VAR person*: Person;

PROCEDURE CharToShort(IN src: ARRAY OF CHAR; OUT dst: ARRAY OF SHORTCHAR);
VAR i: INTEGER;
BEGIN
    i := 0;
    WHILE (i < LEN(src)) & (src[i] # 0X) & (i < LEN(dst) - 1) DO
        dst[i] := SHORT(src[i]); INC(i)
    END;
    dst[i] := 0X
END CharToShort;

PROCEDURE^ LoadFile (fname: Files.Name): BOOLEAN;
PROCEDURE^ LoadLarge (): BOOLEAN;

(* Generic record filler over JsonDom: for every exported field of 'rec', look for
 * a JSON key with the same name and copy the value (int/real/bool/string only). *)
PROCEDURE FillFromJson*(rec: ANYPTR; root: JsonDom.Node; OUT ok: BOOLEAN);
VAR
    item: Meta.Item;
    sc: Meta.Scanner;
    field: Meta.Item;
    fname: Meta.Name;
    key: ARRAY 64 OF SHORTCHAR;
    str: ARRAY 256 OF CHAR;
    s: JsonBase.pchar;
    slen, i: INTEGER;
    r: REAL;
    b: BOOLEAN;
    n: JsonDom.Node;
    any, ok2: BOOLEAN;
BEGIN
    ok := FALSE; any := FALSE;
    IF (rec = NIL) OR (root = NIL) OR (root.typ # JsonDom.obj) THEN RETURN END;
    Meta.GetItem(rec, item);
    IF ~item.Valid() OR (item.typ # Meta.recTyp) THEN RETURN END;
    sc.ConnectTo(item);
    sc.Scan;
    WHILE ~sc.eos DO
        field := sc.this;
        sc.GetObjName(fname);
        CharToShort(fname, key);
        n := JsonDom.Lookup(root, key);
        IF n # NIL THEN
            IF field.typ = Meta.arrTyp THEN
                IF (field.BaseTyp() = Meta.charTyp) & JsonDom.GetString(n, s, slen) THEN
                    JsonDom.DecodeString(s, slen, str, ok2);
                    IF ok2 THEN
                        field.PutStringVal(str, ok2);
                        IF ok2 THEN any := TRUE END
                    END
                END
            ELSIF field.typ IN {Meta.byteTyp, Meta.sIntTyp, Meta.intTyp} THEN
                IF JsonDom.GetInt(n, i) THEN field.PutIntVal(i); any := TRUE END
            ELSIF field.typ = Meta.boolTyp THEN
                IF JsonDom.GetBool(n, b) THEN field.PutBoolVal(b); any := TRUE END
            ELSIF field.typ IN {Meta.sRealTyp, Meta.realTyp} THEN
                IF JsonDom.GetReal(n, r) THEN field.PutRealVal(r); any := TRUE END
            END
        END;
        sc.Scan
    END;
    ok := any
END FillFromJson;

(* 5. Parse a small JSON object with JsonDom and fill a CP record via Meta. *)
PROCEDURE FillPerson*;
VAR s: ARRAY 128 OF CHAR; root: JsonDom.Node; i, res: INTEGER; base: SYSTEM.ADDRESS; ok: BOOLEAN;
BEGIN
    IF person = NIL THEN NEW(person) END;
    person.name := ""; person.age := 0; person.score := 0; person.active := FALSE;
    s := '{"name":"Alice","age":30,"score":95.5,"active":true}';
    i := 0;
    WHILE (i < LEN(s)) & (s[i] # 0X) DO jsonBuf[i] := SHORT(s[i]); INC(i) END;
    base := SYSTEM.ADR(jsonBuf[0]);
    res := JsonDom.Parse(base, i, root);
    IF res # 0 THEN StdLog.String("FillPerson: parse err "); StdLog.Int(res); StdLog.Ln; RETURN END;
    FillFromJson(person, root, ok);
    IF ok THEN
        StdLog.String("Person: name='"); StdLog.String(person.name); StdLog.String("'");
        StdLog.String(" age="); StdLog.Int(person.age);
        StdLog.String(" score="); StdLog.Real(person.score);
        StdLog.String(" active="); StdLog.Bool(person.active); StdLog.Ln
    ELSE
        StdLog.String("FillPerson: failed"); StdLog.Ln
    END
END FillPerson;

(* 6. Load test for the native DOM parser: parse large.json many times. *)
PROCEDURE DomBench*;
CONST iterations = 100;
VAR i, res, nodes: INTEGER; base: SYSTEM.ADDRESS; start: LONGINT; root: JsonDom.Node; doc: JsonDom.Doc;
BEGIN
    IF ~LoadLarge() THEN StdLog.String("large.json not found"); StdLog.Ln; RETURN END;
    base := SYSTEM.ADR(jsonBuf[0]);
    nodes := 0;
    JsonDom.NewDoc(doc);
    start := Services.Ticks();
    FOR i := 1 TO iterations DO
        root := NIL;
        res := JsonDom.ParseInto(doc, base, jsonLen, root);
        IF res # 0 THEN StdLog.String("Dom parse err "); StdLog.Int(res); StdLog.Ln; RETURN END;
        nodes := JsonDom.CountNodes(root)
    END;
    StdLog.String("Dom parse x"); StdLog.Int(iterations); StdLog.String(": ");
    StdLog.Int(Services.Ticks() - start); StdLog.String(" ticks  nodes="); StdLog.Int(nodes); StdLog.Ln
END DomBench;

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

(* Generate the standard large.json benchmark file (1000 users, sum of integer
 * score parts = 5118000) using the streaming JsonWrite serializer. *)
PROCEDURE MakeLarge*;
CONST users = 1000;
VAR w: JsonWrite.Writer; i: INTEGER; name, email, num: ARRAY 64 OF CHAR; ok: BOOLEAN;
BEGIN
    JsonWrite.New(w);
    w.BeginObj; w.Key("users"); w.BeginArr;
    FOR i := 0 TO users - 1 DO
        w.BeginObj;
        w.Key("id"); w.Int(i);
        Strings.IntToString(i, num);
        name := "User" + num; w.Key("name"); w.String(name);
        email := "user" + num + "@test.com"; w.Key("email"); w.String(email);
        w.Key("active"); w.Bool(i MOD 2 = 0);
        w.Key("score"); Strings.IntToString(123 + 10 * i, num); num := num + ".45"; w.Number(num);
        w.EndObj
    END;
    w.EndArr; w.EndObj;
    ok := w.Save(Files.dir.This(""), "large.json");
    IF ok THEN
        StdLog.String("large.json generated ("); StdLog.Int(w.len + 1); StdLog.String(" bytes)"); StdLog.Ln
    ELSE
        StdLog.String("failed to write large.json"); StdLog.Ln
    END
END MakeLarge;

PROCEDURE LoadLarge (): BOOLEAN;
BEGIN
    IF LoadFile("large.json") THEN RETURN TRUE END;
    MakeLarge;
    RETURN LoadFile("large.json")
END LoadLarge;

(* 1. Validate a JSON literal via the dispatcher (C impl if available, else native). *)
PROCEDURE ValidateString*;
VAR s: ARRAY 64 OF SHORTCHAR; i, res: INTEGER; base: SYSTEM.ADDRESS; impl: ARRAY 16 OF CHAR;
BEGIN
    s := '{"name":"bb","scores":[1,2,3],"ok":true}';
    i := 0;
    WHILE (i < LEN(s)) & (s[i] # 0X) DO jsonBuf[i] := s[i]; INC(i) END;
    jsonLen := i;
    base := SYSTEM.ADR(jsonBuf[0]);
    res := JsonApi.Validate(base, jsonLen);
    JsonApi.ImplName(impl);
    StdLog.String("validate literal ("); StdLog.Int(jsonLen); StdLog.String(" bytes)");
    StdLog.String(" -> res="); StdLog.Int(res);
    StdLog.String(" impl="); StdLog.String(impl); StdLog.Ln
END ValidateString;

(* 2. Validate large.json via the dispatcher. *)
PROCEDURE ValidateFile*;
VAR res: INTEGER; base: SYSTEM.ADDRESS; impl: ARRAY 16 OF CHAR;
BEGIN
    IF ~LoadLarge() THEN StdLog.String("large.json not found"); StdLog.Ln; RETURN END;
    base := SYSTEM.ADR(jsonBuf[0]);
    res := JsonApi.Validate(base, jsonLen);
    JsonApi.ImplName(impl);
    StdLog.String("validate large.json ("); StdLog.Int(jsonLen); StdLog.String(" bytes)");
    StdLog.String(" -> res="); StdLog.Int(res);
    StdLog.String(" impl="); StdLog.String(impl); StdLog.Ln
END ValidateFile;

(* 3. Sum all "score" values via the dispatcher (C if available, else native). *)
PROCEDURE SumScores*;
VAR sum: INTEGER; base: SYSTEM.ADDRESS; impl: ARRAY 16 OF CHAR;
BEGIN
    IF ~LoadLarge() THEN StdLog.String("large.json not found"); StdLog.Ln; RETURN END;
    base := SYSTEM.ADR(jsonBuf[0]);
    sum := JsonApi.SumScores(base, jsonLen);
    JsonApi.ImplName(impl);
    StdLog.String("sum scores:  fast("); StdLog.String(impl); StdLog.String(")="); StdLog.Int(sum); StdLog.Ln
END SumScores;

(* 4. Extract user records via the dispatcher and print the first few. *)
PROCEDURE ExtractUsers*;
CONST maxRecords = 2000; show = 5;
VAR records: ARRAY maxRecords OF JsonBase.UserRec;
    i, j, n: INTEGER; recAdr, base: SYSTEM.ADDRESS; ch: SHORTCHAR;
BEGIN
    IF ~LoadLarge() THEN StdLog.String("large.json not found"); StdLog.Ln; RETURN END;
    base := SYSTEM.ADR(jsonBuf[0]);
    recAdr := SYSTEM.ADR(records[0]);
    n := JsonApi.ExtractUsers(base, jsonLen, recAdr, maxRecords);
    StdLog.String("extracted records: "); StdLog.Int(n); StdLog.Ln;
    IF n > show THEN n := show END;
    FOR i := 0 TO n - 1 DO
        StdLog.String("  name='");
        FOR j := 0 TO records[i].nameLen - 1 DO
            ch := records[i].name[j]; StdLog.Char(LONG(ch))
        END;
        StdLog.String("' score="); StdLog.Int(records[i].score); StdLog.Ln
    END
END ExtractUsers;

BEGIN
END JsonExamples.
