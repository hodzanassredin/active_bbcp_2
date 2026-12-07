MODULE AosTFClasses;(** AUTHOR "TF"; PURPOSE "Generic helper"; *)

        IMPORT Strings := CryptoAosStrings, SYSTEM, AO := CryptoAosCompat;

        TYPE
				ANY* = POINTER TO ANYREC;
                ObjectArray* = POINTER TO ARRAY OF ANY;
                List* = POINTER TO EXTENSIBLE RECORD
                        list : ObjectArray;
                        count : AO.SIZE;
                        readLock : AO.SIZE
                END;


        TYPE
                CompareMethod* = (*WARN CONV NOT SUPPORTED: {DELEGATE}*)
PROCEDURE(first, second : ANY): INTEGER;
                SortedList* = POINTER TO EXTENSIBLE RECORD(List)
                        compare : CompareMethod
                END;
                StringMapEntry = POINTER TO EXTENSIBLE RECORD
                        key : Strings.String;
                        value : ANY;
                        next : StringMapEntry;
                        hash : AO.SIZE
                END;
                StringMapEntryArray = POINTER TO ARRAY OF StringMapEntry;
                StringHashMap* = POINTER TO EXTENSIBLE RECORD
                        hashtable : StringMapEntryArray
                END;


        PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: List) New* , NEW;

        BEGIN
                NEW(SELF.list, 8);
                SELF.readLock := 0
        END New;

        PROCEDURE (SELF: List) GetCount* (): AO.SIZE, NEW;

        BEGIN
                RETURN SELF.count
        END GetCount;

        PROCEDURE (SELF: List) Grow , NEW;
                VAR
                        old: ObjectArray;
                        i: AO.SIZE;


        BEGIN
                old := SELF.list;
                NEW(SELF.list, LEN(SELF.list) * 2);
                FOR i := 0 TO SELF.count - 1 DO
                        SELF.list[i] := old[i]
                END
        END Grow;

        PROCEDURE (SELF: List) Add* (x : ANY), NEW, EXTENSIBLE;

        BEGIN

(*NOT SUPPORTED CONV: AWAIT ( readLock Eq  0)*)
;
                IF SELF.count = LEN(SELF.list) THEN
                        SELF.Grow
                END;
                SELF.list[SELF.count] := x;
                INC(SELF.count)
        END Add;

        PROCEDURE (SELF: List) IndexOf* (x : ANY): AO.SIZE, NEW;
                VAR
                        i: AO.SIZE;


        BEGIN
                i := 0;
                WHILE i < SELF.count DO
                        IF SELF.list[i] = x THEN
                                RETURN i
                        END;
                        INC(i)
                END;
                RETURN (-1)
        END IndexOf;

        PROCEDURE (SELF: List) Replace* (x, y : ANY), NEW, EXTENSIBLE;
                VAR
                        i: AO.SIZE;


        BEGIN

(*NOT SUPPORTED CONV: AWAIT ( readLock Eq  0)*);
                i := SELF.IndexOf(x);
                IF i >= 0 THEN
                        SELF.list[i] := y
                END
        END Replace;



        PROCEDURE (SELF: List) Remove* (x : ANY), NEW, EXTENSIBLE;
                VAR
                        i: AO.SIZE;


        BEGIN

(*NOT SUPPORTED CONV: AWAIT ( readLock Eq  0)*);
                i := 0;
                WHILE (i < SELF.count) & (SELF.list[i] # x) DO
                        INC(i)
                END;
                IF i < SELF.count THEN
                        WHILE (i < SELF.count - 1) DO
                                SELF.list[i] := SELF.list[i + 1];
                                INC(i)
                        END;
                        DEC(SELF.count);
                        SELF.list[SELF.count] := NIL
                END
        END Remove;

        PROCEDURE (SELF: List) Clear* , NEW;
                VAR
                        i: AO.SIZE;


        BEGIN

(*NOT SUPPORTED CONV: AWAIT ( readLock Eq  0)*);
                FOR i := 0 TO SELF.count - 1 DO
                        SELF.list[i] := NIL
                END;
                SELF.count := 0
        END Clear;

        PROCEDURE (SELF: List) GetItem* (i : AO.SIZE): ANY, NEW;

        BEGIN
                ASSERT((i >= 0) & (i < SELF.count), 101);
                RETURN SELF.list[i]
        END GetItem;

        PROCEDURE (SELF: List) Lock* , NEW;

        BEGIN
(*WARN CONV NOT SUPPORTED: {EXCLUSIVE}*)
                INC(SELF.readLock);
                ASSERT(SELF.readLock > 0)
        END Lock;

        PROCEDURE (SELF: List) Unlock* , NEW;

        BEGIN
(*WARN CONV NOT SUPPORTED: {EXCLUSIVE}*)
                DEC(SELF.readLock);
                ASSERT(SELF.readLock >= 0)
        END Unlock;

        PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: SortedList) Init* (m : CompareMethod), NEW;

        BEGIN
                SELF.compare := m;
                NEW(SELF.list, 8);
                SELF.readLock := 0
        END Init;

        PROCEDURE (SELF: SortedList) SetCompareMethod* (m : CompareMethod), NEW;

        BEGIN
                SELF.compare := m
        END SetCompareMethod;

        PROCEDURE (SELF: SortedList) FindPosition (x : ANY): AO.SIZE, NEW;
                VAR
                        lowerBound, upperBound: AO.SIZE;
                        middle: AO.SIZE;
                        value: INTEGER;


        BEGIN
                IF SELF.count = 0 THEN
                        RETURN 0
                END;
                IF SELF.compare(SELF.list[0], x) >= 1 THEN
                        RETURN 0
                END;
                IF SELF.compare(SELF.list[SELF.count - 1], x) <= (-1) THEN
                        RETURN SELF.count
                END;
                lowerBound := 0;
                upperBound := SELF.count - 1;
                WHILE (upperBound - lowerBound) > 1 DO
                        middle := (lowerBound + upperBound) DIV 2;
                        value := SELF.compare(SELF.list[middle], x);
                        IF value = 0 THEN
                                RETURN middle
                        END;
                        IF value < 0 THEN
                                lowerBound := middle
                        ELSE
                                upperBound := middle
                        END
                END;
                IF SELF.compare(SELF.list[lowerBound], x) = 0 THEN
                        RETURN lowerBound
                ELSE
                        RETURN upperBound
                END
        END FindPosition;


        PROCEDURE (SELF: SortedList) AddUnlocked (x : ANY), NEW;
                VAR
                        i, pos: AO.SIZE;


        BEGIN
                IF SELF.count = LEN(SELF.list) THEN
                        SELF.Grow
                END;
                pos := SELF.FindPosition(x);
                i := SELF.count - 1;
                WHILE i >= pos DO
                        SELF.list[i + 1] := SELF.list[i];
                        DEC(i)
                END;
                SELF.list[pos] := x;
                INC(SELF.count)
        END AddUnlocked;

        PROCEDURE (SELF: SortedList) Add* (x : ANY);

        BEGIN

(*NOT SUPPORTED CONV: AWAIT ( readLock Eq  0)*);
                SELF.AddUnlocked(x)
        END Add;


PROCEDURE (SELF: SortedList) RemoveUnlocked (x : ANY), NEW;
                VAR
                        i: AO.SIZE;


        BEGIN
                i := 0;
                WHILE (i < SELF.count) & (SELF.list[i] # x) DO
                        INC(i)
                END;
                IF i < SELF.count THEN
                        WHILE (i < SELF.count - 1) DO
                                SELF.list[i] := SELF.list[i + 1];
                                INC(i)
                        END;
                        DEC(SELF.count);
                        SELF.list[SELF.count] := NIL
                END
        END RemoveUnlocked;

        PROCEDURE (SELF: SortedList) Remove* (x : ANY);

        BEGIN

(*NOT SUPPORTED CONV: AWAIT ( readLock Eq  0)*);
                SELF.RemoveUnlocked(x)
        END Remove;

        

        PROCEDURE (SELF: SortedList) Replace* (x, y : ANY);

        BEGIN

(*NOT SUPPORTED CONV: AWAIT ( readLock Eq  0)*);
                SELF.RemoveUnlocked(x);
                SELF.AddUnlocked(y)
        END Replace;

        PROCEDURE (SELF: SortedList) SearchByKey* (x : ANY): ANY, NEW;
                VAR
                        pos: AO.SIZE;


        BEGIN

                pos := SELF.FindPosition(x);
                IF (x = NIL) OR (SELF.list[pos] = NIL) THEN
                        RETURN NIL
                ELSIF SELF.compare(x, SELF.list[pos]) = 0 THEN
                        RETURN SELF.list[pos]
                ELSE
                        RETURN NIL
                END
        END SearchByKey;

        PROCEDURE (SELF: StringHashMap) Init* , NEW;

        BEGIN
                NEW(SELF.hashtable, 256)
        END Init;

        PROCEDURE (SELF: StringHashMap) CalcHash (IN buffer : ARRAY OF SHORTCHAR): AO.SIZE, NEW;
                VAR
                        hash, i: AO.SIZE;
                        ch: SHORTCHAR;


        BEGIN
                hash := 0;
                i := 0;
                ch := buffer[0];
                hash := 0;
                WHILE ch # 0X DO
                        hash := ORD(BITS(SYSTEM.ROT(hash, 7)) / BITS((ORD(ch))));
                        INC(i);
                        ch := buffer[i]
                END;
                RETURN hash
        END CalcHash;

        PROCEDURE (SELF: StringHashMap) Find* (IN key : ARRAY OF SHORTCHAR): ANY, NEW;
                VAR
                        hash: AO.SIZE;
                        e: StringMapEntry;


        BEGIN
                hash := SELF.CalcHash(key);
                e := SELF.hashtable[hash MOD LEN(SELF.hashtable)];
                WHILE (e # NIL) & (e.key^ # key) DO
                        e := e.next
                END;
                IF e # NIL THEN
                        RETURN e.value
                ELSE
                        RETURN NIL
                END
        END Find;

        PROCEDURE (SELF: StringHashMap) Add* (IN key : ARRAY OF SHORTCHAR; value : ANY), NEW;
                VAR
                        hash: AO.SIZE;
                        e: StringMapEntry;


        BEGIN
                IF SELF.Find(key) # NIL THEN
                        HALT(123)
                END;
                hash := SELF.CalcHash(key);
                NEW(e);
                e.hash := hash;
                e.key := Strings.NewString(key);
                e.value := value;
                e.next := SELF.hashtable[hash MOD LEN(SELF.hashtable)];
                SELF.hashtable[hash MOD LEN(SELF.hashtable)] := e
        END Add;

        PROCEDURE (SELF: StringHashMap) GetKeys , NEW;

        BEGIN

        END GetKeys;

END AosTFClasses.