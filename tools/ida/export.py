# Read only. Exports what the data writer and asm2c read from the SMT1 IDB, as TSV files in OUT_DIR (a Windows path).
# Set PART ("segments", "functions", "names", "pointers", "jumptables", "types", "prototypes", "calls") and OUT_DIR
# before running.
# The script ends with run().
import idautils, idc, ida_bytes, ida_funcs, ida_segment, ida_typeinf, ida_nalt, ida_name

WINDOW_START, WINDOW_END = 0x80117790, 0x80125360
SKIP_SEGMENTS = ("io", "exp1", "exp2", "bios", "cachectl")


def get_segments():
    """(name, start, end, delta) per segment the port defines; delta = IDB address - PS1 address."""
    segments = []
    for seg_ea in idautils.Segments():
        seg = ida_segment.getseg(seg_ea)
        name = ida_segment.get_segm_name(seg)
        if name in SKIP_SEGMENTS:
            continue
        delta = seg.start_ea - WINDOW_START if name.startswith("data000") else 0
        segments.append((name, seg.start_ea, seg.end_ea, delta))
    return segments


def get_segment(ea):
    seg = ida_segment.getseg(ea)
    return ida_segment.get_segm_name(seg) if seg else "-"


def get_type_text(ea):
    tif = ida_typeinf.tinfo_t()
    if not ida_nalt.get_tinfo(tif, ea):
        return ""
    return tif._print() if hasattr(tif, "_print") else str(tif)


def export_segments(out):
    out.append("name\tstart\tend\tdelta")
    for name, start, end, delta in get_segments():
        out.append("%s\t%08x\t%08x\t%x" % (name, start, end, delta & 0xFFFFFFFF))


def export_functions(out):
    out.append("start\tend\tname\tsegment\tprototype")
    for ea in idautils.Functions():
        func = ida_funcs.get_func(ea)
        out.append("%08x\t%08x\t%s\t%s\t%s" % (ea, func.end_ea, idc.get_func_name(ea), get_segment(ea),
                                             get_type_text(ea)))


def export_names(out):
    out.append("address\tname\tsize\tkind\tsegment\ttype")
    for ea, name in idautils.Names():
        if get_segment(ea) in SKIP_SEGMENTS:
            continue
        func = ida_funcs.get_func(ea)
        if func and func.start_ea == ea:
            kind, size = "F", func.end_ea - ea
        elif ida_bytes.is_code(ida_bytes.get_flags(ea)):
            kind, size = "L", 0
        else:
            kind, size = "D", ida_bytes.get_item_size(ea)
        out.append("%08x\t%s\t%x\t%s\t%s\t%s" % (ea, name, size, kind, get_segment(ea), get_type_text(ea)))


def get_jump_tables():
    """{table address: (count, element size, function start, jump address)} from IDA's switch info."""
    tables = {}
    for func_ea in idautils.Functions():
        for ea in idautils.FuncItems(func_ea):
            info = ida_nalt.get_switch_info(ea)
            if info:
                tables[info.jumps] = (info.get_jtable_size(), info.get_jtable_element_size(), func_ea, ea)
    return tables


def export_jump_tables(out):
    out.append("table\tcount\telement\tfunction\tjump")
    for table, (count, element, func_ea, ea) in sorted(get_jump_tables().items()):
        out.append("%08x\t%d\t%d\t%s\t%08x" % (table, count, element, idc.get_func_name(func_ea), ea))


def get_scalar_type(tif, offset):
    """The type of the 4-byte scalar at offset inside tif, or None when offset splits a member or lies in padding."""
    while True:
        if tif.is_array():
            element = tif.get_array_element()
            size = element.get_size()
            if size <= 0:
                return None
            tif, offset = element, offset % size
        elif tif.is_udt():
            udt = ida_typeinf.udt_type_data_t()
            if not tif.get_udt_details(udt):
                return None
            found = None
            for member in udt:
                start = member.offset // 8
                if start <= offset < start + member.size // 8:
                    found = member
                    break
            if not found:
                return None
            tif, offset = ida_typeinf.tinfo_t(found.type), offset - found.offset // 8
        else:
            return tif if offset == 0 else None


def is_ram_value(value):
    """PS1 RAM, the scratchpad, or an overlay segment of the combined IDB, whose loader rebased overlay words."""
    return 0x80000000 <= value < 0x80200000 or 0x1F800000 <= value < 0x1F800400 or (
        0x80917790 <= value < 0x84200000 and get_segment(value).startswith("data000"))


def describe_target(ea):
    """name+off of the item or function that holds ea, or - when nothing named does."""
    func = ida_funcs.get_func(ea)
    head = func.start_ea if func else idc.get_item_head(ea)
    name = ida_name.get_name(head)
    if not name:
        prev = ida_bytes.prev_head(ea + 1, 0)
        while prev != idc.BADADDR and not ida_name.get_name(prev) and ea - prev < 0x10000:
            prev = ida_bytes.prev_head(prev, 0)
        if prev == idc.BADADDR or not ida_name.get_name(prev):
            return "-"
        head, name = prev, ida_name.get_name(prev)
    return name if head == ea else "%s+%x" % (name, ea - head)


def classify_word(ea, value, flags, delta, tables):
    """Returns (rule, target) for a word holding a RAM address, rule "" when it stays a number."""
    if any(table <= ea < table + count * element for table, (count, element, _, _) in tables):
        return "jumptable", value + delta
    if ida_bytes.is_off0(flags):
        # An array head holds the xrefs of all its elements, sorted: take the word's own target when listed.
        refs = list(idautils.DataRefsFrom(ea))
        return "offset", value if value in refs or not refs else refs[0]
    target = value + delta if delta and WINDOW_START <= value < WINDOW_END else value
    head = idc.get_item_head(ea)
    tif = ida_typeinf.tinfo_t()
    if ida_nalt.get_tinfo(tif, head):
        scalar = get_scalar_type(tif, ea - head)
        if scalar is not None and scalar.is_ptr():
            return "typed", target
        return "", target
    func = ida_funcs.get_func(target)
    if (func and func.start_ea == target) or ida_name.get_name(target):
        return "named", target
    return "", target


def export_pointers(out):
    """Every aligned data word holding a RAM or scratchpad address, with the rule that makes it a pointer or not."""
    tables = list(get_jump_tables().items())
    out.append("address\tsegment\tvalue\trule\ttarget\tsymbol")
    for name, start, end, delta in get_segments():
        ea = start
        while ea + 4 <= end:
            flags = ida_bytes.get_flags(ea)
            if ida_bytes.is_code(flags):
                ea += 4
                continue
            value = ida_bytes.get_dword(ea)
            if is_ram_value(value) or (ida_bytes.is_off0(flags)):
                rule, target = classify_word(ea, value, flags, delta, tables)
                out.append("%08x\t%s\t%08x\t%s\t%08x\t%s" % (ea, name, value, rule or "number", target,
                                                             describe_target(target)))
            ea += 4


def export_types(out):
    """Struct layouts: one row per member (struct, size, member, offset, size, pointer), plus the C declarations."""
    til = ida_typeinf.get_idati()
    out.append("struct\tsize\tmember\toffset\tmember_size\tpointer\ttype")
    for ordinal in range(1, ida_typeinf.get_ordinal_limit(til)):
        tif = ida_typeinf.tinfo_t()
        if not tif.get_numbered_type(til, ordinal) or not tif.is_udt():
            continue
        udt = ida_typeinf.udt_type_data_t()
        if not tif.get_udt_details(udt):
            continue
        name = tif.get_type_name()
        for member in udt:
            out.append("%s\t%x\t%s\t%x\t%x\t%d\t%s" % (name, tif.get_size(), member.name, member.offset // 8,
                                                       member.size // 8, 1 if member.type.is_ptr() else 0,
                                                       str(member.type)))
    decls = idc.print_decls(",".join(str(i) for i in range(1, ida_typeinf.get_ordinal_limit(til))),
                            idc.PDF_INCL_DEPS | idc.PDF_DEF_FWD)
    with open(OUT_DIR + "\\types.h", "w") as f:
        f.write(decls or "")


def describe_type(tif):
    """A type as asm2c reads it: class (v void, i integer, p pointer, l 64-bit, s struct or union, f float, x other),
    size, s for signed, then the C spelling."""
    size = tif.get_size()
    if tif.is_void():
        kind = "v"
    elif tif.is_ptr() or tif.is_array():
        kind = "p"
    elif tif.is_floating():
        kind = "f"
    elif tif.is_udt():
        kind = "s"
    elif tif.is_integral() or tif.is_enum() or tif.is_bool():
        kind = "l" if size == 8 else "i"
    else:
        kind = "x"
    signed = "s" if kind == "i" and tif.is_signed() else ""
    size = 0 if size in (ida_typeinf.BADSIZE, 0xFFFFFFFFFFFFFFFF) else size
    return "%s%d%s;%s" % (kind, size, signed, tif._print())


def describe_function_type(tif):
    """Variadic flag, return type and parameter types of a function type, tab separated."""
    data = ida_typeinf.func_type_data_t()
    if not tif.get_func_details(data):
        return None
    fields = ["1" if tif.is_vararg_cc() else "0",
              describe_type(data.rettype)]
    fields += [describe_type(a.type) for a in data]
    return "\t".join(fields)


def export_prototypes(out):
    out.append("start\tname\tvariadic\treturn\tparameters...")
    for ea in idautils.Functions():
        if get_segment(ea) in SKIP_SEGMENTS:
            continue
        tif = ida_typeinf.tinfo_t()
        described = describe_function_type(tif) if ida_nalt.get_tinfo(tif, ea) else None
        out.append("%08x\t%s\t%s" % (ea, idc.get_func_name(ea), described or "-"))


def export_calls(out):
    """Indirect calls (jalr, and jr through a register that is no jump table): the type Hex-Rays gives the called
    pointer at the site, and whether that type comes from a cast of an untyped pointer (the IDB gives no type)."""
    import ida_hexrays, ida_ua
    out.append("site\tfunction\tsource\tvariadic\treturn\tparameters...")
    sites = {}
    for ea in idautils.Functions():
        if get_segment(ea) in SKIP_SEGMENTS:
            continue
        for head in idautils.FuncItems(ea):
            word = ida_bytes.get_dword(head)
            if word >> 26 == 0 and (word & 63) in (8, 9) and (word >> 21 & 31) != 31:
                if (word & 63) == 8 and ida_nalt.get_switch_info(ida_nalt.switch_info_t(), head):
                    continue
                sites.setdefault(ea, []).append(head)

    class Visitor(ida_hexrays.ctree_visitor_t):
        def __init__(self, wanted):
            ida_hexrays.ctree_visitor_t.__init__(self, ida_hexrays.CV_FAST)
            self.wanted, self.found = wanted, {}

        def visit_expr(self, e):
            # A cot_obj callee of pointer type is a global function pointer; of function type, a direct call.
            if e.op == ida_hexrays.cot_call and e.ea in self.wanted and (e.x.op != ida_hexrays.cot_obj or e.x.type.is_ptr()):
                callee = e.x
                source = "typed"
                # Hex-Rays casts a typed pointer to the argument registers it sees set, which can be stale words:
                # the pointer's own IDB type is the call's type then.
                if callee.op == ida_hexrays.cot_cast:
                    inner = ida_typeinf.tinfo_t(callee.x.type)
                    if inner.is_ptr() and inner.get_pointed_object().is_func():
                        callee = callee.x
                    else:
                        source = "cast"
                tif = ida_typeinf.tinfo_t(callee.type)
                if tif.is_ptr():
                    tif = tif.get_pointed_object()
                self.found[e.ea] = (source, describe_function_type(tif))
            return 0

    for ea, heads in sorted(sites.items()):
        try:
            # Hex-Rays keeps a cached ctree after a global's type changes: decompile afresh.
            cfunc = ida_hexrays.decompile(ea, None, ida_hexrays.DECOMP_NO_CACHE)
        except Exception:
            cfunc = None
        visitor = Visitor(set(heads))
        if cfunc:
            visitor.apply_to(cfunc.body, None)
        for head in heads:
            source, described = visitor.found.get(head, ("none", None))
            out.append("%08x\t%s\t%s\t%s" % (head, idc.get_func_name(ea), source, described or "-"))


def run():
    out = []
    parts = {"segments": export_segments, "functions": export_functions, "names": export_names,
             "pointers": export_pointers, "jumptables": export_jump_tables, "types": export_types,
             "prototypes": export_prototypes, "calls": export_calls}
    parts[PART](out)
    with open(OUT_DIR + "\\" + PART + ".tsv", "w") as f:
        f.write("\n".join(out) + "\n")
    return len(out)


run()
