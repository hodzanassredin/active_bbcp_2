# -*- coding: utf-8 -*-
"""Команды gdb для отладки BlackBox (amd64): карта модулей, адрес -> Модуль.Процедура:строка, стек по цепочке rbp,
нити, номер трапа. Руководство — docs/debugging-gdb.md.

Подключение (в gdb):   source tools/gdb/bb.py        (или в ~/.gdbinit; путь к репозиторию — BB_ROOT)

  bb-load [адрес]      прочитать список модулей (адрес переменной Kernel.modList; без аргумента — найти сканированием;
                       перечитывать после загрузки новых модулей)
  bb-modules [часть]   карта модулей: имя, код, данные, ссылки; можно отфильтровать по части имени
  bb-where адрес       модуль, процедура, смещение, позиция в исходнике, файл:строка (выражение gdb: $pc, 0x41ad2100)
  bb-bt [N]            стек текущей нити по цепочке rbp (BB строит кадры push rbp; mov rbp,rsp)
  bb-threads           все нити: где стоит каждая (BB-процедура или функция libc)
  bb-trapno            номер трапа SIGILL в текущем pc (HALT n / ASSERT / индекс / type guard)

Модули BB грузятся из .ocf в mmap-арену; у исполняемого файла нет их символов — gdb сам видит только ядро-загрузчик
и libc. Всё, что про модули, читает этот скрипт из памяти процесса так же, как Kernel.GetRefFrame.
Раскладка записи Module, смещения: см. DevModMap.Print (layout=…); ниже — значения сборки amd64.
"""
import gdb
import os
import re

# Раскладка Kernel.Module на amd64 (DevModMap.Print -> layout). Менять только вместе с Kernel.cp.
OFF_NEXT, OFF_REFCNT, OFF_CSIZE, OFF_DSIZE = 0, 12, 64, 68
OFF_CODE, OFF_DATA, OFF_REFS, OFF_NAME = 80, 88, 96, 152

_state = {"modlist": None, "mods": []}


def _mem(addr, n):
    return bytes(gdb.selected_inferior().read_memory(addr, n))


def _u64(addr):
    return int.from_bytes(_mem(addr, 8), "little")


def _i32(addr):
    return int.from_bytes(_mem(addr, 4), "little", signed=True)


def _cstr(addr, limit=64):
    b = _mem(addr, limit)
    return b.split(b"\0", 1)[0].decode("utf-8", "replace")


def _is_ident(s):
    return bool(re.match(r"^[A-Za-z][A-Za-z0-9_]*$", s))


def _read_chain(head):
    """Идти по next от записи head; None, если цепочка не похожа на список модулей."""
    mods, seen, rec = [], set(), head
    while rec:
        if rec in seen or len(mods) > 5000:
            return None
        seen.add(rec)
        try:
            name = _cstr(rec + OFF_NAME, 48)
            if not _is_ident(name):
                return None
            mods.append({
                "rec": rec, "name": name,
                "refcnt": _i32(rec + OFF_REFCNT),
                "csize": _i32(rec + OFF_CSIZE), "dsize": _i32(rec + OFF_DSIZE),
                "code": _u64(rec + OFF_CODE), "data": _u64(rec + OFF_DATA), "refs": _u64(rec + OFF_REFS),
            })
            rec = _u64(rec + OFF_NEXT)
        except gdb.MemoryError:
            return None
    return mods


def _writable_ranges():
    """Где искать Kernel.modList: ядро — статический не-PIE файл, его .data/.bss лежат в самом низу адресного
    пространства (0x400000 и выше). В core-файле анонимных отображений info proc mappings не показывает,
    поэтому просто перебираем страницы от 0x400000 до 0x1000000, нечитаемые пропуская."""
    return [(0x400000, 0x1000000)]


def _find_modlist():
    for lo, hi in _writable_ranges():
        for base in range(lo, hi, 4096):
            try:
                page = _mem(base, min(4096, hi - base))
            except gdb.MemoryError:
                continue
            for i in range(0, len(page) - 7, 8):
                p = int.from_bytes(page[i:i + 8], "little")
                if p < 0x1000000 or p > 0x7f0000000000 or p % 8:
                    continue
                chain = _read_chain(p)
                if chain and len(chain) >= 3 and chain[-1]["name"] == "Kernel":
                    return base + i
    return None


def load(addr=None):
    if addr is None:
        addr = _state["modlist"] or _find_modlist()
        if addr is None:
            raise gdb.GdbError("bb-load: Kernel.modList не найден; процесс уже запущен? "
                               "Адрес печатает DevModMap.Print (строка modlist) — bb-load 0x…")
    head = _u64(addr)
    mods = _read_chain(head)
    if mods is None:
        raise gdb.GdbError("bb-load: по адресу 0x%x нет списка модулей" % addr)
    _state["modlist"], _state["mods"] = addr, mods
    return mods


def _mods():
    if not _state["mods"]:
        load()
    return _state["mods"]


def _find_module(pc):
    for m in _mods():
        if m["code"] <= pc < m["code"] + m["csize"]:
            return m
    return None


# --- ссылки модуля (порт Kernel.RefNum / GetRefProc / SourcePos) ---

class _Refs:
    def __init__(self, addr):
        self.addr = addr

    def ch(self):
        b = _mem(self.addr, 1)[0]
        self.addr += 1
        return b

    def peek(self):
        return _mem(self.addr, 1)[0]

    def num(self):
        s, n = 0, 0
        ch = self.ch()
        while ch >= 128:
            n += (ch - 128) << s
            s += 7
            ch = self.ch()
        low = ch % 64 - ch // 64 * 64
        return n + (low << s)

    def name(self):
        out = bytearray()
        ch = self.ch()
        while ch != 0:
            out.append(ch)
            ch = self.ch()
        return out.decode("utf-8", "replace")


def _procs(m):
    """Список (начало, конец, имя) процедур модуля. В ссылках записан КОНЕЦ процедуры (GetRefFrameDo ищет первую
    процедуру с pc < конец), началом считается конец предыдущей."""
    r = _Refs(m["refs"])
    res = []
    ch = r.peek()
    while ch != 0:
        while 0 < ch < 0xFC:  # srcref: {dAdr, dPos}
            r.ch()
            r.num()
            ch = r.peek()
        if ch == 0xFC:
            r.ch()
            e = r.num()
            res.append((res[-1][1] if res else 0, e, r.name()))
            ch = r.peek()
        while ch >= 0xFD:  # переменные: Mode, Form, adr, Name
            r.ch()
            f = r.ch()
            if f == 0x10:
                r.addr += 8  # amd64: указатель на дескриптор типа (в 32-разрядном ядре 4)
            r.num()
            r.name()
            ch = r.peek()
    return res


def _source_pos(m, code_pos):
    r = _Refs(m["refs"])
    pos, ad = 0, 0
    ch = r.peek()
    while ch != 0:
        while 0 < ch < 0xFC:
            ad += r.ch()
            d = r.num()
            if ad > code_pos:
                return pos
            pos += d
            ch = r.peek()
        if ch == 0xFC:
            r.ch()
            d = r.num()
            r.name()
            ch = r.peek()
            if d > code_pos and pos > 0:
                return pos
        while ch >= 0xFD:
            r.ch()
            f = r.ch()
            if f == 0x10:
                r.addr += 8  # amd64: указатель на дескриптор типа (в 32-разрядном ядре 4)
            r.num()
            r.name()
            ch = r.peek()
    return -1


def _root():
    """Корень репозитория: BB_ROOT, иначе вверх от каталога скрипта или от текущего каталога до tools/gdb/bb.py."""
    if os.environ.get("BB_ROOT"):
        return os.environ["BB_ROOT"]
    starts = []
    try:
        starts.append(os.path.dirname(os.path.abspath(__file__)))
    except NameError:  # gdb source не задаёт __file__
        pass
    starts.append(os.getcwd())
    for d in starts:
        while True:
            if os.path.isfile(os.path.join(d, "tools", "gdb", "bb.py")):
                return d
            parent = os.path.dirname(d)
            if parent == d:
                break
            d = parent
    return os.getcwd()


def _source_file(modname):
    """Исходник модуля Подсистема+Имя: <корень>/<Подсистема>/Mod*/<Имя>.cp (подсистему — перебором разбиения)."""
    root = _root()
    for i in range(1, len(modname)):
        sub, rest = modname[:i], modname[i:]
        sd = os.path.join(root, sub)
        if not os.path.isdir(sd):
            continue
        for d in sorted(os.listdir(sd)):
            if d.startswith("Mod"):
                p = os.path.join(sd, d, rest + ".cp")
                if os.path.isfile(p):
                    return p
    # модули без префикса подсистемы (Kernel, Meta, Dialog, ... — подсистема System/Lin): Mod64 раньше Mod
    for sub in ("System", "Lin"):
        for d in ("Mod64", "Mod"):
            p = os.path.join(root, sub, d, modname + ".cp")
            if os.path.isfile(p):
                return p
    return None


def _line_of(path, pos):
    try:
        text = open(path, "rb").read().decode("utf-8", "replace")
    except OSError:
        return None
    if pos < 0 or pos > len(text):
        return None
    return text.count("\n", 0, pos) + 1


def locate(pc):
    """Строка вида Модуль.Процедура+смещение [@позиция файл:строка] или None, если pc не в модуле BB."""
    m = _find_module(pc)
    if m is None:
        return None
    off = pc - m["code"]
    if m["refcnt"] < 0:
        return "%s.<unloaded>+0x%x" % (m["name"], off)
    procs = _procs(m)
    pname, start = "?", 0
    for a, e, n in procs:
        if a <= off < e:
            pname, start = n, a
            break
    pos = _source_pos(m, off)
    s = "%s.%s+0x%x" % (m["name"], pname, off - start)
    if pos >= 0:
        s += " [@=%d" % pos
        f = _source_file(m["name"])
        if f:
            ln = _line_of(f, pos)
            s += " %s:%s" % (os.path.relpath(f, _root()), ln if ln else "?")
        s += "]"
    return s


def _eval_addr(arg):
    v = gdb.parse_and_eval(arg)
    return int(v.cast(gdb.lookup_type("unsigned long")))


def _gdb_symbol(pc):
    try:
        s = gdb.execute("info symbol 0x%x" % pc, to_string=True).strip()
    except gdb.error:
        return "?"
    return "?" if s.startswith("No symbol") else s


def backtrace(pc, fp, limit=64):
    out = []
    first = True
    for i in range(limit):
        where = locate(pc if first else pc - 1) or _gdb_symbol(pc)
        out.append("#%-2d 0x%016x %s" % (i, pc, where))
        first = False
        if fp == 0 or fp % 4:  # кадры BB выровнены на 4, не на 8
            break
        try:
            nfp, npc = _u64(fp), _u64(fp + 8)
        except gdb.MemoryError:
            break
        if npc == 0 or (nfp != 0 and nfp <= fp):
            if npc:
                out.append("#%-2d 0x%016x %s" % (i + 1, npc, locate(npc - 1) or _gdb_symbol(npc)))
            break
        pc, fp = npc, nfp
    return out


class _Load(gdb.Command):
    """bb-load [адрес] — прочитать список модулей BlackBox (адрес Kernel.modList; без аргумента — найти)."""

    def __init__(self):
        super().__init__("bb-load", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        mods = load(_eval_addr(arg) if arg.strip() else None)
        gdb.write("bb: модулей %d, modList=0x%x\n" % (len(mods), _state["modlist"]))


class _Modules(gdb.Command):
    """bb-modules [часть имени] — карта модулей: имя, код, данные, ссылки."""

    def __init__(self):
        super().__init__("bb-modules", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        load(_state["modlist"])
        for m in _state["mods"]:
            if arg.strip() and arg.strip().lower() not in m["name"].lower():
                continue
            gdb.write("%-24s code=0x%x..0x%x data=0x%x+%d refs=0x%x%s\n" % (
                m["name"], m["code"], m["code"] + m["csize"], m["data"], m["dsize"], m["refs"],
                " [unloaded]" if m["refcnt"] < 0 else ""))


class _Where(gdb.Command):
    """bb-where адрес — модуль, процедура, смещение, позиция в исходнике и строка файла."""

    def __init__(self):
        super().__init__("bb-where", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        if not arg.strip():
            raise gdb.GdbError("bb-where адрес (например $pc)")
        pc = _eval_addr(arg)
        gdb.write((locate(pc) or ("не модуль BB: " + _gdb_symbol(pc))) + "\n")


class _Bt(gdb.Command):
    """bb-bt [N] — стек текущей нити по цепочке rbp, с именами модулей, процедур и строками."""

    def __init__(self):
        super().__init__("bb-bt", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        n = int(arg) if arg.strip() else 64
        pc, fp = _eval_addr("$pc"), _eval_addr("$rbp")
        for ln in backtrace(pc, fp, n):
            gdb.write(ln + "\n")


class _Threads(gdb.Command):
    """bb-threads — все нити: верхний кадр каждой (процедура BB или функция libc) и стек BB-части."""

    def __init__(self):
        super().__init__("bb-threads", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        cur = gdb.selected_thread()
        try:
            for th in gdb.selected_inferior().threads():
                th.switch()
                pc, fp = _eval_addr("$pc"), _eval_addr("$rbp")
                gdb.write("нить %d (LWP %d) %s\n" % (th.num, th.ptid[1], th.name or ""))
                for ln in backtrace(pc, fp, 8):
                    gdb.write("    " + ln + "\n")
        finally:
            if cur is not None:
                cur.switch()


class _TrapNo(gdb.Command):
    """bb-trapno — номер трапа по SIGILL: код ядра кладёт номер байтом после ud2-подобной вставки (см. руководство)."""

    def __init__(self):
        super().__init__("bb-trapno", gdb.COMMAND_USER)

    def invoke(self, arg, from_tty):
        pc = _eval_addr("$pc")
        b = _mem(pc, 8)
        gdb.write("байты по pc: %s\n" % " ".join("%02x" % x for x in b))
        if b[0] == 0x8D and b[1] == 0xF0:
            gdb.write("номер трапа: %d\n" % b[2])
        else:
            gdb.write("шаблон 8D F0 nn не найден: сигнал не от HALT/ASSERT BB\n")


for _c in (_Load, _Modules, _Where, _Bt, _Threads, _TrapNo):
    _c()
