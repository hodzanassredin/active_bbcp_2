MODULE JsonCHook;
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

(* C implementation hook for JsonApi. This module is only loadable when
 * libjson_fast.so is present; JsonApi's body tries Kernel.LoadMod("JsonCHook")
 * and falls back to the native scanner on failure.
 *)

IMPORT JsonApi, JsonC, JsonBase, SYSTEM;

TYPE
    CHook = POINTER TO RECORD (JsonApi.Hook) END;

PROCEDURE (h: CHook) Validate* (base, len: INTEGER): INTEGER;
BEGIN
    RETURN JsonC.Validate(SYSTEM.VAL(JsonBase.pchar, base), len)
END Validate;

PROCEDURE (h: CHook) ExtractUsers* (base, len, recAdr, maxRec: INTEGER): INTEGER;
BEGIN
    RETURN JsonC.ExtractUsers(SYSTEM.VAL(JsonBase.pchar, base), len, recAdr, maxRec)
END ExtractUsers;

PROCEDURE (h: CHook) SumScores* (base, len: INTEGER): INTEGER;
BEGIN
    RETURN JsonC.SumScores(SYSTEM.VAL(JsonBase.pchar, base), len)
END SumScores;

PROCEDURE Install;
    VAR h: CHook;
BEGIN
    NEW(h); JsonApi.SetHook(h)
END Install;

BEGIN
    Install
END JsonCHook.
