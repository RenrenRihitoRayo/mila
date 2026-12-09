#!/usr/bin/env python3

# This project is licensed under the GNU Affero General Public License

from clang import cindex
import sys
import os
import re

typedefs = set()
enums = set()
structs = set()

type_maps = {}
enums_value = {}
use_libffi = False

array_normalize_pattern = re.compile(r"\d+")

def normalize_arrays(t):
    if t.kind in (cindex.TypeKind.CONSTANTARRAY, cindex.TypeKind.INCOMPLETEARRAY):
        elem_type = t.get_array_element_type()
        # create a pointer type by getting canonical and adding pointer
        # Note: clang.cindex does not allow creating a new Type object, so 
        # in practice, you just treat it as "elem_type*" in spelling
        # For the purpose of wrapper generation, returning the element type
        # with an annotation works:
        class PointerType:
            def __init__(self, base):
                self.base = base
                self.spelling = base.spelling + " *"
        return PointerType(elem_type)
    return t

mila_to_c = {
    "char[]": "(char*){value}->v",
    "char *": "(char*){value}->v",
    "const char *": "(char*){value}->v",
    "char": "(char)(({value})->type == T_STRING ? GET_STRING({value})[0] : to_int({value}))",
    "int": "(int)to_int({value})",
    "long": "to_int({value})",
    "float": "(float)to_double({value})",
    "double": "to_double({value})",
    "void *": "GET_OPAQUE({value})",
    "const void*": "(const void*)GET_OPAQUE({value})",
    "unsigned int": "to_uint({value})",
    "_Bool": "GET_BOOL({value})",
    "bool": "GET_BOOL({value})",
    "unsigned char": "(unsigned char)(GET_INTEGER({value}))",
    "Value *": "{value}"
}

mila_to_c_ptr = {
    "char[]": "&{value}->v",
    "char *": "&{value}->v",
    "const char *": "&{value}->v",
    "int": "(int*)GET_INTEGER_REF({value})",
    "long": "(long*)GET_INTEGER_REF({value})",
    "float": "&{value}->v",
    "double": "&{value}->v",
    "void *": "&{value}->v",
    "const void*": "&{value}->v",
    "unsigned int": "&{value}->v",
    "_Bool": "&{value}->v",
    "bool": "&{value}->v",
    "unsigned char": "(unsigned char*)(GET_INTEGER_REF({value}))",
    "Value *": "&{value}"
}

c_to_mila = {
    "char *": "vstring_dup({value})",
    "const char *": "vstring_dup({value})",
    "int": "vint((long){value})",
    "long": "vint({value})",
    "float": "vfloat((double){value})",
    "double": "vfloat({value})",
    "void *": "vopaque({value})",
    "const void *": "vopaque({value})",
    "unsigned int": "vint({value})",
    "_Bool": "vbool({value})",
    "bool": "vbool({value})",
    "unsigned char": "vint({value})",
    "Value *": "(Value*){value}",
    "char[]": "vstring_dup({value})"
}

c_to_ffi = {
    "char *": "ffi_type_pointer",
    "long": "ffi_type_slong",
    "unsigned long": "ffi_type_ulong",
    "double": "ffi_type_double",
    "_Bool": "ffi_type_int",
    "bool": "ffi_type_int",
    "void *": "ffi_type_pointer",
    "int": "ffi_type_sint",
    "unsigned int": "ffi_type_uint",
}

# --------------------------------------------------
# HELPERS
# --------------------------------------------------

def remove_array_sizes(text):
    return re.sub(array_normalize_pattern, "", text)

def field_from_mila(ftype, expr):
    """C expression converting a mila Value* into a struct field value."""
    if ftype.spelling in mila_to_c:
        return mila_to_c[ftype.spelling].format(value=expr)
    if not hasattr(ftype, 'get_canonical'):   # normalize_arrays shim
        return expr
    k = ftype.get_canonical().kind
    if k == cindex.TypeKind.CONSTANTARRAY:   # memcpy source
        return f"GET_OPAQUE({expr})"
    if k == cindex.TypeKind.RECORD:       # struct/union by value
        return f"*(({ftype.spelling}*)GET_OPAQUE({expr}))"
    if k == cindex.TypeKind.POINTER:
        return f"({ftype.spelling})GET_OPAQUE({expr})"
    if k == cindex.TypeKind.ENUM:
        return f"({ftype.spelling})to_int({expr})"
    return expr

def is_fnptr(t):
    """True for (typedef'd) function pointers; tolerant of libclang versions."""
    try:
        c = t.get_canonical()
        if "(*)" in c.spelling or "(*)" in t.spelling:
            return True
        if c.kind == cindex.TypeKind.POINTER:
            pk = c.get_pointee().get_canonical().kind
            return pk in (cindex.TypeKind.FUNCTIONPROTO, cindex.TypeKind.FUNCTIONNOPROTO)
        # typedef whose underlying type is a function pointer
        d = t.get_declaration()
        if d.kind == cindex.CursorKind.TYPEDEF_DECL:
            return is_fnptr(d.underlying_typedef_type)
    except Exception:
        pass
    return False

def normalize_type(t):
    return type_maps.get(t, t).replace("const ", "").replace("restrict", "")

def collect_types(cursor):
    def visit(node):

        # typedefs
        if node.kind == cindex.CursorKind.TYPEDEF_DECL and node.spelling:
            decl_type = node.underlying_typedef_type
            decl_cursor = decl_type.get_declaration()

            dname = decl_cursor.spelling
            anon = (not dname) or "unnamed" in dname or "anonymous" in dname \
                or (hasattr(decl_cursor, "is_anonymous") and decl_cursor.is_anonymous())
            if anon and decl_cursor.kind in (cindex.CursorKind.STRUCT_DECL,
                                             cindex.CursorKind.UNION_DECL,
                                             cindex.CursorKind.ENUM_DECL):
                # typedef'd anonymous struct/union/enum: the typedef IS the name
                typedefs.add(node.spelling)
                type_maps[node.spelling] = node.spelling
            elif dname:
                typedefs.add(node.spelling)
                type_maps[node.spelling] = dname
            else:
                typedefs.add(node.spelling)
                type_maps[node.spelling] = "void*"

        # structs
        elif node.kind == cindex.CursorKind.STRUCT_DECL and node.spelling:
            structs.add(node.spelling)

        # enums
        elif node.kind == cindex.CursorKind.ENUM_DECL and node.spelling:
            enums.add(node.spelling)
            for const in node.get_children():
                if const.kind == cindex.CursorKind.ENUM_CONSTANT_DECL:
                    enums_value[f"{node.spelling}.{const.spelling}"] = const.enum_value

        elif node.kind == (cindex.CursorKind.MACRO_DEFINITION, 
                     cindex.CursorKind.MACRO_INSTANTIATION):
            print(f"Found Macro: {node.displayname}")
            print(f"  Kind: {node.kind.name}")
            print(f"  Location: Line {node.location.line}, Col {node.location.column}")
            
            # Tokenize the macro to extract its value or arguments
            tokens = list(node.get_tokens())
            if tokens:
                value = "".join([t.spelling for t in tokens[1:]])
                print(f"  Raw Tokens: {value}")

        for c in node.get_children():
            visit(c)

    visit(cursor)

def get_field_attributes(field_cursor):
    no_getter = False
    no_setter = False
    
    try:
        if field_cursor.location.file:
            filename = field_cursor.location.file.name
            extent = field_cursor.extent
            
            with open(filename, 'r') as f:
                lines = f.readlines()
                start_line = extent.start.line - 1
                end_line = extent.end.line
                
                field_text = ''.join(lines[start_line:end_line])
                
                if "no_getter" in field_text:
                    no_getter = True
                if "no_setter" in field_text:
                    no_setter = True
    except:
        pass
    
    return no_getter, no_setter

def make_struct_constructor(cursor):
    if cursor.kind != cindex.CursorKind.STRUCT_DECL:
        raise ValueError("Cursor must be a struct declaration")

    struct_name = cursor.spelling

    if " " in repr(struct_name):
        return "", []

    fields = []
    field_attrs = {}
    for child in cursor.get_children():
        if child.kind == cindex.CursorKind.FIELD_DECL:
            fields.append((child.type, child.spelling))
            field_attrs[child.spelling] = get_field_attributes(child)

    names = [(struct_name, f"_type_mila_{struct_name}_new")]
    pre_lines = []
    lines = [f"Value* _type_mila_{struct_name}_new(Env* e, int argc, Value** argv) {{",
             f"    (void)e;",
             f"    if(argc != {len(fields)}) return verror(\"{struct_name}_new: expected {len(fields)} arguments, got %i\", argc);",
             f"    {struct_name}* tmp = ({struct_name}*)malloc(sizeof({struct_name}));"]

    for i, (ftype, fname) in enumerate(fields):
        no_getter, no_setter = field_attrs.get(fname, (False, False))
        
        if ftype.kind == cindex.TypeKind.CONSTANTARRAY:
            ftype = type("cindex.Type", (object,), {
                "kind": ftype.kind,
                "get_array_size": ftype.get_array_size,
                "get_array_element_type": ftype.get_array_element_type,
                "spelling": remove_array_sizes(ftype.spelling)
            })
        fname_access = f"(({struct_name}*)(argv[0]->v))->"
        
        if not no_getter:
            names.append((f"{struct_name}.get_{fname}", f"_type_mila_{struct_name}_get_{fname}"))
            pre_lines.extend([
                f"Value* _type_mila_{struct_name}_get_{fname}(Env* env, int argc, Value** argv) {{",
                f"    if (argc != 1) return verror(\"{struct_name}.get_{fname}({struct_name} s): Expected 1 argument!\");",
                f"    return {c_to_mila.get(ftype.spelling, 'vopaque(' + ('&' if not ftype.spelling.endswith('*') else '' ) + '{value})').format(value=fname_access+fname)};"
                 "}",
                 ""
            ])
        
        if not no_setter:
            names.append((f"{struct_name}.set_{fname}", f"_type_mila_{struct_name}_set_{fname}"))
            pre_lines.extend([
                f"Value* _type_mila_{struct_name}_set_{fname}(Env* env, int argc, Value** argv) {{",
                f"    if (argc != 2) return verror(\"{struct_name}.get_{fname}({struct_name} s, {ftype.spelling} {fname}): Expected 2 arguments!\");",
                f"    {fname_access+fname} = {field_from_mila(ftype, 'argv[1]')};"
                if ftype.kind != cindex.TypeKind.CONSTANTARRAY else
                (   f"    memcpy({fname_access+fname}, {field_from_mila(ftype, 'argv[1]')}, sizeof({fname_access+fname}));"
                    if not ftype.spelling.startswith("char") else
                    f"    strncpy({fname_access+fname}, {field_from_mila(ftype, 'argv[1]')}, sizeof({fname_access+fname}));"
                ),
                 "    return vnull();",
                 "}",
                 ""
            ])
        
        # Handle arrays
        if ftype.kind == cindex.TypeKind.CONSTANTARRAY:
            size = ftype.get_array_size()
            str_ftype = normalize_arrays(ftype).spelling
            str_ftype = mila_to_c.get(str_ftype, f"{{value}}->v").format(value=f"argv[{i}]")
            if ftype.spelling.startswith("char"):
                lines.append(f"    strncpy(tmp->{fname}, {str_ftype}, sizeof(tmp->{fname}));")
            else:
                lines.append(f"    memcpy(tmp->{fname}, {str_ftype}, sizeof(tmp->{fname}));")

        elif ftype.kind == cindex.TypeKind.RECORD:
            lines.append(
                f"    memcpy(&tmp->{fname}, argv[{i}]->v, sizeof(tmp->{fname}));"
            )
        # Handle nested structs
        elif ftype.kind == cindex.TypeKind.RECORD and ftype.get_declaration().kind == cindex.CursorKind.STRUCT_DECL:
            nested_name = ftype.spelling or ftype.get_declaration().spelling
            lines.append(f"    tmp->{fname} = *({nested_name}*)argv[{i}]->v;")

        # Handle numeric / pointer types
        else:
            conv = mila_to_c.get(ftype.spelling, f"*(({ftype.spelling}*)argv[{i}]->v)")
            if ftype.spelling == "char *":
                lines.append(f"    tmp->{fname} = mila_strdup({conv.format(value=f'argv[{i}]')});")
            else:
                lines.append(f"    tmp->{fname} = {conv.format(value=f'argv[{i}]')};")

    lines.append(f"    return vowned_opaque_extra(tmp, NULL, \"struct {struct_name}\");")
    lines.append("}")
    
    return "\n".join(pre_lines + lines + [""]), names
def gen_variadic_wrapper(func):
    global use_libffi
    use_libffi = True
    name = func["name"]
    ret = func["return"]
    fixed_amount = len(func["params"])

    types = []
    lines = []

    for i, p in enumerate(func["params"]):
        t = p["type"]
        types.append(f"{t} {p['name']}")

        if t in typedefs or t in structs:
            lines.append(f"(({t}*)argv[{i}]->v)")
        elif t in enums:
            lines.append(f"({t}*)&argv[{i}]->v")
        else:
            lines.append(
                mila_to_c_ptr.get(t, "{value}->v").format(value=f"argv[{i}]")
            )
        lines[-1] = f"types[{i}] = &{c_to_ffi.get(t, 'ffi_type_pointer')};\n    values[{i}] = "\
        + lines[-1] + ";"

    return f"""
Value* native_mila_{name}(Env* e, int argc, Value** argv) {{
    (void)e;

    if (argc < {fixed_amount})
        return verror("{name}({', '.join(types)}, ...): missing required arguments");

    ffi_cif cif;

    int fixed = {fixed_amount};
    int total = argc;

    ffi_type *types[total];
    void *values[total];

    {(chr(10)+'    ').join(lines)}

    for (int i = fixed; i < argc; i++) {{
        Value *v = argv[i];

        switch(v->type) {{
            case T_INT:
                types[i] = &ffi_type_slong;
                values[i] = &v->v;
                break;

            case T_UINT:
                types[i] = &ffi_type_ulong;
                values[i] = &v->v;
                break;

            case T_FLOAT:
                types[i] = &ffi_type_double;
                values[i] = &v->v;
                break;

            case T_BOOL:
                types[i] = &ffi_type_sint;
                values[i] = &v->v;
                break;

            case T_OWNED_OPAQUE:
            case T_OPAQUE:
                types[i] = &ffi_type_pointer;
                values[i] = &v->v;
                break;

            case T_STRING:
                types[i] = &ffi_type_pointer;
                values[i] = &v->v;
                break;

            default:
                return verror("Passed an unsuported type `%s` to `{name}`", GET_TYPENAME(argv[i]));
        }}
    }}

    {(ret + ' res;') if ret != "void" else ""}

    ffi_prep_cif_var(
        &cif,
        FFI_DEFAULT_ABI,
        fixed,
        total,
        &{c_to_ffi.get(ret, "ffi_type_void")},
        types
    );

    ffi_call(
        &cif,
        FFI_FN({name}),
        {"&res" if ret != "void" else "NULL"},
        values
    );

    return {c_to_mila.get(ret, "vopaque({value})").format(value="res") if ret != "void" else "vnull()"};
}}
"""

def gen_normal_wrapper(func):
    name = func["name"]
    ret = func["return"]
    params = func["params"]

    arg_list = []
    types = []

    for i, p in enumerate(params):
        t = p["type"]
        types.append(f"{t} {p['name']}")

        if p.get("fnptr"):   # callback: pass raw pointer, keep real type
            arg_list.append(f"({p['orig']})GET_OPAQUE(argv[{i}])")
        elif t in typedefs or t in structs:
            arg_list.append(f"*(({t}*)GET_OPAQUE(argv[{i}]))")
        elif t in enums:
            arg_list.append(f"({t})to_int(argv[{i}])")
        else:
            arg_list.append(
                mila_to_c.get(t, "{value}->v").format(value=f"argv[{i}]")
            )

    if ret == "void":
        return f"""
Value* native_mila_{name}(Env* e, int argc, Value** argv) {{
    (void)e;
    if(argc != {len(params)})
        return verror("{name}: wrong arg count");

    {name}(\n        {',\n        '.join(arg_list)}\n    );
    return vnull();
}}
"""
    elif ret in structs or ret in typedefs:
        return f"""
Value* native_mila_{name}(Env* e, int argc, Value** argv) {{
    (void)e;
    if(argc != {len(params)})
        return verror("{name}: wrong arg count");
    {ret}* res = ({ret}*)malloc(sizeof({ret})); 
    *res = {name}(\n        {',\n        '.join(arg_list)}\n    );
    return vowned_opaque_extra(res, NULL, "struct {ret}");
}}
"""
    return f"""
Value* native_mila_{name}(Env* e, int argc, Value** argv) {{
    (void)e;
    if(argc != {len(params)})
        return verror("{name}: wrong arg count");

    {ret} res = {name}(
        {',\n        '.join(arg_list)}
    );
    return {c_to_mila.get(ret, "vopaque({value})").format(value="res")};
}}
"""

def gen_wrapper(func):
    if func["variadic"]:
        return gen_variadic_wrapper(func)
    return gen_normal_wrapper(func)

def gen_wrap(file_path, module_name=None):
    functions = parse_functions(file_path)

    code = []
    names = []

    # generate function wrappers
    for func in functions:
        if func["name"].startswith("_"):
            continue

        func_name = func["name"]
        if func["variadic"]:
            code.append(gen_variadic_wrapper(func))
        else:
            code.append(gen_normal_wrapper(func))

        names.append((func_name, f"native_mila_{func_name}"))

    # generate struct constructors
    index = cindex.Index.create()
    tu = index.parse(file_path, args=["-I."])
    for cursor in tu.cursor.get_children():
        if cursor.kind == cindex.CursorKind.STRUCT_DECL and cursor.spelling in structs \
                and cursor.is_definition() and cursor.type.get_size() > 0:  # skip opaque/incomplete

            ctor_code, ctor_exports = make_struct_constructor(cursor)
            code.append(ctor_code)
            names.extend(ctor_exports)

    # emit native table
    res = "\n".join(code)
    res += "\nconst NativeEntry lib_function_entries[] = {\n"
    for name, alias in names:
        if module_name:
            name = f"{module_name}.{name}"
        res += f'    {{"{name}", {alias}}},\n'
    res += "    {NULL, NULL}\n};\n"

    # emit enum constants
    res += "\nvoid _mila_lib_init(Env* e) {\n"
    for name, value in enums_value.items():
        if module_name:
            name = f"{module_name}.{name}"
        res += f'    env_set_raw(e, "{name}", vint({value}));\n'
    res += "}\n"

    return res

def compiler_builtin_includes():
    """Dirs holding stdarg.h/stddef.h/stdbool.h (compiler-provided, no libc).
    Without them -nostdinc makes libclang bail out and every type turns into int."""
    import subprocess
    dirs = []
    for cmd in (["clang", "-print-resource-dir"], ["gcc", "-print-file-name=include"],
                ["cc", "-print-file-name=include"]):
        try:
            out = subprocess.run(cmd, capture_output=True, text=True).stdout.strip()
        except OSError:
            continue
        if cmd[1] == "-print-resource-dir":
            out = os.path.join(out, "include")
        if out and os.path.isfile(os.path.join(out, "stdarg.h")) and out not in dirs:
            dirs.append(out)
    return dirs

def parse_functions(filename):
    index = cindex.Index.create()
    sysinc = [a for d in compiler_builtin_includes() for a in ("-isystem", d)]
    tu = index.parse(filename,
        args=["-I.", "-nostdinc"] + sysinc,
        options=cindex.TranslationUnit.PARSE_DETAILED_PROCESSING_RECORD
    )

    for d in tu.diagnostics:
        if d.severity >= cindex.Diagnostic.Error:
            print(f"header_gen: parse {d.location.file}:{d.location.line}: {d.spelling}", file=sys.stderr)

    collect_types(tu.cursor)

    functions = []

    macro_locations = {}  # Map (line, col) -> macro name
    expression_types = {} # Map (line, col) -> C type string


    def visit(node, parent_node=None):
        if node.kind == cindex.CursorKind.FUNCTION_DECL and \
                any(f["name"] == node.spelling for f in functions):
            pass  # redeclared (e.g. header re-declares a lib function): wrap once
        elif node.kind == cindex.CursorKind.FUNCTION_DECL:

            functions.append({
                "name": node.spelling,
                "return": node.result_type.spelling,
                "variadic": node.type.is_function_variadic(),
                "params": [
                    {"name": a.spelling, "type": normalize_type(a.type.spelling),
                     "orig": a.type.spelling,
                     "fnptr": is_fnptr(a.type)}
                    for a in node.get_arguments()
                ]
            })

        elif node.kind == cindex.CursorKind.MACRO_INSTANTIATION:
            loc = node.location
            if loc.file and loc.file.name == filename:
                macro_locations[(loc.line, loc.column)] = node.spelling

        # Step 2: Log types of real expressions evaluated at those same locations
        # We ignore unexposed or invalid types to get the true calculated C type
        elif node.type and node.type.kind != cindex.TypeKind.INVALID:
            loc = node.location
            if loc.file and loc.file.name == filename:
                # Store the evaluated text type (e.g. "int")
                expression_types[(loc.line, loc.column)] = node.type.spelling


        # During your AST traversal:
        elif node.kind == cindex.CursorKind.MACRO_INSTANTIATION:
            # Safe check: use the parent passed down from the recursive traversal
            if parent_node and hasattr(parent_node, 'type') and parent_node.type.spelling:
                print(f"Macro {node.spelling} used in a context of type: {parent_node.type.spelling}")
            else:
                # Fallback: check if the node's built-in parent attributes exist
                actual_parent = node.semantic_parent or node.lexical_parent
                if actual_parent and hasattr(actual_parent, 'type'):
                    print(f"Macro {node.spelling} used in a context of type: {actual_parent.type.spelling}")
                else:
                    print(f"Macro {node.spelling} used in an un-typed context.")



        elif node.kind == cindex.CursorKind.MACRO_DEFINITION:
            # print(f"Found Macro: {node.displayname}")
            # print(f"  Kind: {node.kind.name}")
            # print(f"  Location: Line {node.location.line}, Col {node.location.column}")

            # Tokenize the macro to extract its value or arguments
            tokens = list(node.get_tokens())
            name = tokens[0]
            args = []
            body = []
            if tokens:
                in_args = False
                macro = [t.spelling for t in tokens[1:]]
                i = 0
                while i < len(macro):
                    if macro[i] == '(' and not in_args and not args:
                        in_args = True
                    elif in_args and macro[i] == '(':
                        in_args = False
                        body.extend(args)
                        args.clear()
                    elif in_args and macro[i] == ')':
                        in_args = False
                    elif in_args and macro[i] != ')':
                        if macro[i].isalnum():
                            args.append(macro[i])
                    else:
                        body.append(macro[i])
                    i += 1
            # print("  Args:", ", ".join(args))
            # print("  Body:", " ".join(body))

        for c in node.get_children():
            visit(c, node)

    for (line, col), macro_name in macro_locations.items():
        # Look up what the type engine resolved at this exact coordinate
        inferred_type = expression_types.get((line, col), "unknown")
        print(f"Macro '{macro_name}' instantiated at line {line}, col {col} resolves to type: {inferred_type}")

    visit(tu.cursor)
    return functions

if len(sys.argv) < 2:
    print("usage: gen.py <file.h> <namespace>")
    sys.exit(1)

file_path = os.path.abspath(sys.argv[1])
out_path = file_path.replace(".h", ".mila-wrap.c")

final = f'#ifndef _GNU_SOURCE\n#define _GNU_SOURCE\n#endif\n/*==== AUTO GENERATED WRAPPERS ====*/\n// Any errors and bugs must be reported to ensure the best experience with this generator.\n\n#define ML_LIB\n#include "mila.c"\n#include "{file_path}"\n\n'
final += gen_wrap(file_path, sys.argv[2] if len(sys.argv) == 3 else None)
final = final if not use_libffi else final.replace("#define ML_LIB", "#include <ffi.h>\n#define ML_LIB", 1)

with open(out_path, "w") as f:
    f.write(final)