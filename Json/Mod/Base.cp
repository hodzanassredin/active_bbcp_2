MODULE JsonBase;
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

(* Shared types for the Json subsystem. *)

IMPORT SYSTEM;

TYPE
    pchar* = POINTER TO ARRAY [untagged] OF SHORTCHAR;

    UserRec* = RECORD
        name*: pchar;
        nameLen*: INTEGER;
        score*: INTEGER
    END;

END JsonBase.
