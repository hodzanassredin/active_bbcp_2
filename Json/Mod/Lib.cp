MODULE JsonLib ["libbbjson.so"];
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

(* FFI interface to vincenthz/libjson (SAX parser) via the bbjson C wrapper. *)

IMPORT SYSTEM;

TYPE
    pchar* = POINTER TO ARRAY [untagged] OF SHORTCHAR;

(* Parse the whole buffer with a no-op callback. 0 = valid JSON, else JSON_ERROR_*. *)
PROCEDURE [ccall16] Validate* ["bbjson_validate"] (json: pchar; len: INTEGER): INTEGER;

(* Parse and sum integer parts of all "score" values. Returns sum, or negative error. *)
PROCEDURE [ccall16] SumScores* ["bbjson_sum_scores"] (json: pchar; len: INTEGER): INTEGER;

END JsonLib.
