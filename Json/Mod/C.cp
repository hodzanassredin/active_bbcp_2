MODULE JsonC ["libjson_fast.so"];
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

(* FFI interface to the fast 32-bit C JSON library. *)

IMPORT SYSTEM, JsonBase;

TYPE
    pchar* = JsonBase.pchar;
    UserRec* = JsonBase.UserRec;

PROCEDURE [ccall16] Validate* ["json_fast_validate"] (json: pchar; len: INTEGER): INTEGER;

PROCEDURE [ccall16] ExtractUsers* ["json_fast_extract_users"] (
    json: pchar; len: INTEGER; records: INTEGER; maxRecords: INTEGER
): INTEGER;

PROCEDURE [ccall16] SumScores* ["json_fast_sum_scores"] (json: pchar; len: INTEGER): INTEGER;

END JsonC.
