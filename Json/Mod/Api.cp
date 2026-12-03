MODULE JsonApi;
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

(* Dispatcher: the default hook is the native Component Pascal scanner.
 * JsonCHook replaces it with the C implementation at load time when
 * libjson_fast.so is available (Kernel.LoadMod below). If loading JsonCHook
 * fails, the native hook remains active.
 *)

IMPORT JsonBase, JsonNative, SYSTEM;

TYPE
    Hook* = POINTER TO ABSTRACT RECORD END;
    UserRec* = JsonBase.UserRec;

    NativeHook = POINTER TO RECORD (Hook) END;

VAR hook: Hook;
    isC: BOOLEAN;

PROCEDURE SetHook* (h: Hook);
BEGIN
    IF h # NIL THEN
        hook := h; isC := TRUE
    END
END SetHook;

PROCEDURE (h: Hook) Validate* (base: SYSTEM.ADDRESS; len: INTEGER): INTEGER, NEW, ABSTRACT;
PROCEDURE (h: Hook) ExtractUsers* (base: SYSTEM.ADDRESS; len: INTEGER; recAdr: SYSTEM.ADDRESS; maxRec: INTEGER): INTEGER, NEW, ABSTRACT;
PROCEDURE (h: Hook) SumScores* (base: SYSTEM.ADDRESS; len: INTEGER): INTEGER, NEW, ABSTRACT;

PROCEDURE (h: NativeHook) Validate* (base: SYSTEM.ADDRESS; len: INTEGER): INTEGER;
BEGIN
    RETURN JsonNative.ValidateBuffer(base, len)
END Validate;

PROCEDURE (h: NativeHook) ExtractUsers* (base: SYSTEM.ADDRESS; len: INTEGER; recAdr: SYSTEM.ADDRESS; maxRec: INTEGER): INTEGER;
BEGIN
    RETURN JsonNative.ExtractUsers(base, len, recAdr, maxRec)
END ExtractUsers;

PROCEDURE (h: NativeHook) SumScores* (base: SYSTEM.ADDRESS; len: INTEGER): INTEGER;
BEGIN
    RETURN JsonNative.SumScores(base, len)
END SumScores;

(* Validate a JSON buffer given by base address and length.
 * Returns 0 on success, negative error code otherwise. *)
PROCEDURE Validate* (base: SYSTEM.ADDRESS; len: INTEGER): INTEGER;
BEGIN
    RETURN hook.Validate(base, len)
END Validate;

(* Extract user records from the large.json layout.
 * recAdr is the address of an array of UserRec.
 * Returns count of records, or negative error code. *)
PROCEDURE ExtractUsers* (base: SYSTEM.ADDRESS; len: INTEGER; recAdr: SYSTEM.ADDRESS; maxRec: INTEGER): INTEGER;
BEGIN
    RETURN hook.ExtractUsers(base, len, recAdr, maxRec)
END ExtractUsers;

(* Sum the integer parts of all "score" values. *)
PROCEDURE SumScores* (base: SYSTEM.ADDRESS; len: INTEGER): INTEGER;
BEGIN
    RETURN hook.SumScores(base, len)
END SumScores;

(* Name of the implementation actually in use: "C" or "native". *)
PROCEDURE ImplName* (OUT name: ARRAY OF CHAR);
BEGIN
    IF isC THEN name := "C" ELSE name := "native" END
END ImplName;

PROCEDURE InstallNative;
    VAR h: NativeHook;
BEGIN
    NEW(h); hook := h; isC := FALSE
END InstallNative;

BEGIN
    InstallNative
END JsonApi.
