#!/usr/bin/env python3
"""gen_lua_eng — the C API in Lua, generated from its headers (DR-0028).

Every `ENG_API` function in include/eng/*.h reaches a game script as
`eng.<name>` (engCreateEntity -> eng.createEntity), or is named below with the
reason it does not. Writes src/capi/eng_lua.gen.inc, which src/capi/eng_lua.cpp
includes: one wrapper per function whose parameters and results Lua can carry
as they are, the struct readers they need, and every ENG_* constant.

A function is one of three things, and the generator fails on any other:

  generated  its types are all ones this file maps (below), so it is written
             here, and a header change regenerates it;
  by hand    MANUAL: written in src/capi/eng_lua.cpp, which must hold
             `ENG_LUA_MANUAL(engName)` for it (arrays, buffers, descriptions,
             component bytes as tables, iteration);
  excluded   EXCLUDED, with the reason a game script must not, or cannot, call
             it: a program's lifecycle, raw pointers, code on other threads.

So a function added to a header and not placed is a build failure, with this
message, not a hole in what Lua can reach. `--check` fails when the generated
file is stale or a function is unplaced (ctest: lua_eng_current).

Mapping, as every eng binding does it: EngWorld* and EngEngine* are the
script's own (never passed); integers, handles and entities (self.entity
too) are integers; a float is a finite number; EngBool is a boolean;
EngVec3 is {x=,y=,z=}; a string parameter named *_or_null may be nil; out
parameters are returned, in order, after the call succeeds. A failed EngResult
returns nil, engGetLastErrorMessage(), the code (assert() reads it as is).

    python3 scripts/gen_lua_eng.py          # write
    python3 scripts/gen_lua_eng.py --check  # exit 1 if stale or unplaced
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_eng_client  # noqa: E402  (the one parser of the headers)

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "src" / "capi" / "eng_lua.gen.inc"
MANUAL_SRC = REPO / "src" / "capi" / "eng_lua.cpp"
# The one list of what each language can do (WO-110): its "By area" table
# names every function a script has, and its "C only" row every one it has not.
GUIDE = REPO / "docs" / "guides" / "scripting-api.md"

# Not reachable from a game script, each with why. A script runs inside a
# frame of a world it was given, on the main thread, in a sandbox.
EXCLUDED = {
    "engCreateEngine": "a program's lifecycle: the engine is the host's, and a script runs inside it",
    "engUiBeginFrame": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiEndFrame": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiPushNav": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiNeedsFrame": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiCreatePanel": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiCreateImage": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiDestroyImage": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiDestroyPanel": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiBeginPanelFrame": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiEndPanelFrame": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engUiPanelNeedsFrame": "a UI is built with libgui's widgets, which Lua has no binding for yet (WO-067)",
    "engDestroyEngine": "a program's lifecycle",
    "engRun": "a program's loop; a script runs inside a frame",
    "engStep": "a program's loop; from inside a frame it is refused",
    "engStepWithDelta": "a program's loop; from inside a frame it is refused",
    "engPumpEvents": "a program's loop: OS events are the program's",
    "engWaitEvents": "a program's loop: OS events are the program's",
    "engNextEvent": "the program's event queue: what a script took, the program would never see",
    "engCreateWorld": "a program's lifecycle: a script is given its world",
    "engDestroyWorld": "a program's lifecycle: a script is given its world",
    "engCreateWindow": "a program's lifecycle; from inside a frame it is refused",
    "engDestroyWindow": "a program's lifecycle; from inside a frame it is refused",
    "engGetProjectWindowDesc": "the desc engCreateWindow takes, which a script never calls",
    "engGetWorldEngine": "a raw pointer; the script's engine is implied in every engine call",
    "engGetProc": "C function pointers, for modules built as shared libraries",
    "engQueryBegin": "raw column pointers; eng.queryEntities iterates for a script",
    "engGetComponents": "raw arrays for a renderer's batch read; a script reads each with eng.getComponent",
    "engGetEntityParents": "raw arrays for a renderer's batch read; a script reads each with eng.getEntityParent",
    "engQueryNext": "raw column pointers; eng.queryEntities iterates for a script",
    "engQueryEnd": "raw column pointers; eng.queryEntities iterates for a script",
    "engMarkChanged": "rows of a raw batch; eng.setComponent marks what it writes",
    "engCreateSystem": "a C function the engine calls; a script's onUpdate is its system",
    "engDestroySystem": "a script makes no systems (engCreateSystem)",
    "engParallelFor": "runs on worker threads, and a Lua state is one thread's",
    "engRunOnMain": "a script already runs on the main thread",
    "engCheckComponentSize": "C struct sizes; a script reads and writes components as tables",
    "engGetComponentSize": "C struct sizes; a script reads and writes components as tables",
    "engSetSimulationPaused": "a script runs in the simulation's steps: paused, none runs to resume it; a pause is the program's, from its frame",
    "engIsSimulationPaused": "a script runs in the simulation's steps, so it is never paused while one runs (engSetSimulationPaused)",
}

# What only a script has: the Lua face of C that is EXCLUDED, written in
# src/capi/eng_lua.cpp's kManual.
LUA_ONLY = {
    "queryEntities": "eng.queryEntities(query) -> {entity, ...}: engQueryBegin/Next/End, as a list",
}

# Written in src/capi/eng_lua.cpp, as ENG_LUA_MANUAL(name), with the Lua shape.
MANUAL = {
    "engGetEntityName": "eng.getEntityName(e) -> name",
    "engGetUserDataDir": "eng.getUserDataDir() -> path (saves, settings, logs)",
    "engGetEntityStableId": "eng.getEntityStableId(e) -> id (an integer)",
    "engFindEntityByStableId": "eng.findEntityByStableId(id) -> entity or 0",
    "engRegisterComponent": "eng.registerComponent{name=, fields={{name=, type=, count=}}, flags=} -> component",
    "engAddComponent": "eng.addComponent(e, component, values?) -> true",
    "engGetComponent": "eng.getComponent(e, component) -> {field = value}",
    "engSetComponent": "eng.setComponent(e, component, {field = value}) -> true",
    "engCreateQuery": "eng.createQuery{{component, access}, ...} -> query",
    "engCreateBlob": "eng.createBlob(bytes) -> blob",
    "engGetBlob": "eng.getBlob(blob) -> bytes (a string)",
    "engSetBlob": "eng.setBlob(blob, bytes) -> true",
    "engReadChanges": "eng.readChanges(stream) -> {{entity=, kind=}, ...}",
    "engRaycast": "eng.raycast{origin=, direction=, max_distance=} -> {hit=, entity=, point=, normal=, distance=}",
    "engGetContacts": "eng.getContacts() -> {{self=, other=, point=, normal=, speed=, kind=}, ...}",
    "engGetEntityContacts": "eng.getEntityContacts(e) -> contacts, as eng.getContacts",
    "engNavFindPath": "eng.navFindPath(from, to) -> {{x=,y=,z=}, ...}",
    "engGetMonitors": "eng.getMonitors() -> {monitor, ...}",
    "engGetMonitorModes": "eng.getMonitorModes(monitor) -> {{width=, height=, refresh_hz=}, ...}",
}

# A path a script names is checked like every script path (script_paths.h):
# inside the project, an ordinary file, never a device (BUG-0130).
PATHS = {
    ("engPlaySound", "path"): "Audio",
    ("engPlaySoundAt", "path"): "Audio",
    ("engPlayAnimation", "clip"): "Script",
    **{(f, "path"): "Cooked" for f in ("engLoadMesh", "engLoadTexture", "engRequestMesh", "engRequestTexture",
                                       "engGetLoadedMesh", "engGetLoadedTexture", "engIsAssetLoading")},
    **{(f, "path"): "Scene" for f in ("engLoadScene", "engPreloadScene", "engIsSceneReady", "engChangeScene",
                                      "engSpawnPrefab")},
}

INTS = {"uint8_t", "int8_t", "uint16_t", "int16_t", "uint32_t", "int32_t", "uint64_t", "int64_t"}
FLOATS = {"float", "double"}


class Types:
    """What the headers declare: integer typedefs, value structs, constants."""

    def __init__(self) -> None:
        self.ints: set[str] = set(INTS)
        self.structs: dict[str, list[tuple[str, str, str]]] = {}   # name -> (type, field, array)
        self.consts: list[tuple[str, int]] = []
        self.component_structs: set[str] = set()
        # What a game sees: the headers <eng/engine.h> includes. Provider ABIs
        # (eng_renderer.h, ...) are for the modules that implement them.
        umbrella = (gen_eng_client.HEADERS / "engine.h").read_text(encoding="utf-8")
        for name in re.findall(r'#include\s+"(eng_\w+\.h)"', umbrella):
            h = gen_eng_client.HEADERS / name
            text = gen_eng_client._COMMENT.sub(" ", h.read_text(encoding="utf-8"))
            for m in re.finditer(r"typedef\s+(u?int(?:8|16|32|64)_t)\s+(Eng\w+)\s*;", text):
                self.ints.add(m.group(2))
            for m in re.finditer(r"typedef\s+struct\s+(Eng\w+)\s*\{(.*?)\}\s*\1\s*;", text, re.S):
                self.structs[m.group(1)] = self._fields(m.group(2))
                if h.name == "eng_components.h":
                    self.component_structs.add(m.group(1))
            self._constants(text)
        self.ints.discard("EngResult")
        self.ints.discard("EngBool")

    @staticmethod
    def _fields(body: str) -> list[tuple[str, str, str]]:
        out = []
        for decl in body.split(";"):
            decl = " ".join(decl.split())
            if not decl:
                continue
            if "(" in decl:   # a function pointer
                out.append(("fnptr", decl, ""))
                continue
            m = re.match(r"((?:const\s+)?[A-Za-z_]\w*(?:\s*\*+\s*(?:const\s*)?)*)\s+(.*)$", decl)
            if not m:
                out.append(("?", decl, ""))
                continue
            base = m.group(1).replace(" ", "")
            for name in m.group(2).split(","):
                name = name.strip()
                stars = len(name) - len(name.lstrip("*"))
                name = name.lstrip("*").strip()
                arr = ""
                am = re.match(r"(\w+)\s*\[(.*)\]$", name)
                if am:
                    name, arr = am.group(1), am.group(2)
                out.append((base + "*" * stars, name, arr))
        return out

    def _constants(self, text: str) -> None:
        for m in re.finditer(r"#\s*define\s+(ENG_[A-Z0-9_]+)\s+([0-9]+)u?\s*$", text, re.M):
            self.consts.append((m.group(1), int(m.group(2))))
        for m in re.finditer(r"\benum\s*\{(.*?)\}", text, re.S):
            value = -1
            for item in m.group(1).split(","):
                item = " ".join(item.split())
                if not item:
                    continue
                if "=" in item:
                    name, expr = (s.strip() for s in item.split("=", 1))
                    expr = re.sub(r"(\d+)u\b", r"\1", expr)
                    if not re.fullmatch(r"[-0-9 ()<|]+", expr):
                        sys.exit(f"gen_lua_eng: cannot evaluate {name} = {expr}")
                    value = int(eval(expr, {"__builtins__": {}}))   # digits, -, <<, |, (): checked above
                else:
                    name = item
                    value += 1
                if name.startswith("ENG_"):
                    self.consts.append((name, value))

    def simple_struct(self, name: str) -> bool:
        """A struct a script reads whole: no pointers, arrays, or functions."""
        fields = self.structs.get(name)
        if not fields:
            return False
        for t, f, arr in fields:
            if f.startswith("reserved"):
                continue   # padding: never read, never written
            if arr or "*" in t or t == "fnptr":
                if not (arr and (t == "char" or (numeric_array(arr) and (t in self.ints or t in FLOATS)))):
                    return False
            elif not (t in self.ints or t in FLOATS or t in ("EngBool", "EngVec3", "EngQuat", "char")
                      or (t != name and self.simple_struct(t))):
                return False
        return True


def numeric_array(arr: str) -> bool:
    """A fixed array a script sees as a Lua list: up to 16 values."""
    return arr.isdigit() and 0 < int(arr) <= 16


def split_params(params: str) -> list[tuple[str, str]]:
    if params in ("", "void"):
        return []
    out = []
    for p in params.split(","):
        p = " ".join(p.split())
        m = re.match(r"(.*?)([A-Za-z_]\w*)\s*(\[[^\]]*\])?$", p)
        out.append(((m.group(1) + (m.group(3) or "")).replace(" *", "*").strip(), m.group(2)))
    return out


class Unsupported(Exception):
    pass


def lua_name(c_name: str) -> str:
    n = c_name[3:]
    return n[0].lower() + n[1:]


def wrapper(ret: str, name: str, params: str, types: Types) -> str:
    """The C++ for one generated wrapper, or Unsupported naming why not."""
    body, call, outs = [], [], []
    arg = 1
    needs_world = needs_engine = False
    for ptype, pname in split_params(params):
        t = ptype.replace("const ", "").strip()
        if t == "EngWorld*":
            needs_world = True
            call.append("w")
        elif t == "EngEngine*":
            needs_engine = True
            call.append("e")
        elif pname.startswith("out") and t.endswith("*") and "[" not in ptype:
            base = t[:-1]
            if base in types.ints or base in FLOATS or base in ("EngBool", "EngVec3"):
                body.append(f"    {base} {pname}{{}};")
                call.append(f"&{pname}")
                outs.append((base, pname))
            elif types.simple_struct(base):
                sized = any(f == "struct_size" for _t, f, _a in types.structs[base])
                body.append(f"    {base} {pname}{{}};")
                if sized:
                    body.append(f"    {pname}.struct_size = (uint32_t)sizeof({base});")
                call.append(f"&{pname}")
                outs.append((base, pname))
            else:
                raise Unsupported(f"out parameter '{pname}' is {ptype}")
        elif t.endswith("*") and ptype.startswith("const ") and types.simple_struct(t[:-1]):
            base = t[:-1]
            body.append(f"    {base} {pname}_v{{}};")
            if pname.endswith("_or_null"):
                body.append(f"    const {base}* {pname} = lua_isnoneornil(L, {arg}) ? nullptr : &{pname}_v;")
                body.append(f"    if ({pname}) check_{base}(L, {arg}, {pname}_v);")
            else:
                body.append(f"    check_{base}(L, {arg}, {pname}_v);")
                body.append(f"    const {base}* {pname} = &{pname}_v;")
            call.append(pname)
            arg += 1
        elif "*" in t and t != "char*":
            raise Unsupported(f"parameter '{pname}' is {ptype}")
        elif "[" in ptype:
            raise Unsupported(f"parameter '{pname}' is an array")
        elif t == "char*":
            kind = PATHS.get((name, pname))
            if kind:
                body.append(f"    const char* {pname} = luaeng::checkPath(L, {arg}, ScriptHost::FileKind::{kind});")
            elif pname.endswith("_or_null"):
                body.append(f"    const char* {pname} = luaL_optstring(L, {arg}, nullptr);")
            else:
                body.append(f"    const char* {pname} = luaL_checkstring(L, {arg});")
            call.append(pname)
            arg += 1
        elif t == "EngEntity":
            opt = "opt" if pname.endswith("_or_0") else "check"
            body.append(f"    const EngEntity {pname} = luaeng::{opt}Entity(L, {arg});")
            call.append(pname)
            arg += 1
        elif t in types.ints:
            body.append(f"    const {t} {pname} = luaeng::checkIntArg<{t}>(L, {arg});")
            call.append(pname)
            arg += 1
        elif t in FLOATS:
            body.append(f"    const {t} {pname} = ({t})luaeng::checkFloat(L, {arg});")
            call.append(pname)
            arg += 1
        elif t == "EngBool":
            body.append(f"    const EngBool {pname} = lua_toboolean(L, {arg}) ? ENG_TRUE : ENG_FALSE;")
            call.append(pname)
            arg += 1
        elif t == "EngVec3":
            body.append(f"    const EngVec3 {pname} = luaeng::checkVec3(L, {arg});")
            call.append(pname)
            arg += 1
        else:
            raise Unsupported(f"parameter '{pname}' is {ptype}")
    head = [f"static int l_{name}(lua_State* L) {{"]
    # Every argument is checked before the world is taken, and nothing after the
    # call raises but a push: a Lua error is a longjmp, which runs no destructor.
    if needs_world:
        body.append("    EngWorld* const w = luaeng::world(L);")
    if needs_engine:
        body.append("    EngEngine* const e = luaeng::engine(L);")
    expr = f"{name}({', '.join(call)})"
    tail = []
    r = ret.replace("const ", "").strip()
    if r == "EngResult":
        tail.append(f"    const EngResult r = {expr};")
        tail.append("    if (r != ENG_OK) return luaeng::failed(L, r);")
        if not outs:
            tail.append("    lua_pushboolean(L, 1);")
            tail.append("    return 1;")
        else:
            for base, pname in outs:
                tail.append("    " + push(base, pname, types) + ";")
            tail.append(f"    return {len(outs)};")
    else:
        if outs:
            raise Unsupported("out parameters on a call that returns no EngResult")
        if r == "void":
            tail += [f"    {expr};", "    return 0;"]
        elif r == "EngBool":
            tail += [f"    lua_pushboolean(L, {expr} != ENG_FALSE);", "    return 1;"]
        elif r in types.ints:
            tail += [f"    lua_pushinteger(L, (lua_Integer){expr});", "    return 1;"]
        elif r in FLOATS:
            tail += [f"    lua_pushnumber(L, (lua_Number){expr});", "    return 1;"]
        elif r == "char*":
            tail += [f"    const char* s = {expr};", "    if (s) lua_pushstring(L, s); else lua_pushnil(L);", "    return 1;"]
        else:
            raise Unsupported(f"returns {ret}")
    return "\n".join(head + body + tail) + "\n}\n"


def push(base: str, expr: str, types: Types) -> str:
    if base in types.ints:
        return f"lua_pushinteger(L, (lua_Integer){expr})"
    if base in FLOATS:
        return f"lua_pushnumber(L, (lua_Number){expr})"
    if base == "EngBool":
        return f"lua_pushboolean(L, {expr} != ENG_FALSE)"
    if base == "EngVec3":
        return f"luaeng::pushVec3(L, {expr})"
    if base == "EngQuat":
        return f"luaeng::pushQuat(L, {expr})"
    if base in types.structs:
        return f"push_{base}(L, {expr})"
    raise Unsupported(f"cannot push {base}")


def struct_pusher(name: str, types: Types) -> str:
    lines = [f"[[maybe_unused]] static void push_{name}(lua_State* L, const {name}& v) {{",
             "    lua_newtable(L);"]
    for t, f, arr in types.structs[name]:
        if f == "struct_size" or f.startswith("reserved"):
            continue
        if arr and t == "char":
            lines.append(f"    lua_pushstring(L, v.{f}); lua_setfield(L, -2, \"{f}\");")
        elif arr:
            lines.append(f"    lua_createtable(L, {arr}, 0);")
            lines.append(f"    for (int i = 0; i < {arr}; ++i) {{ {push(t, f'v.{f}[i]', types)}; lua_rawseti(L, -2, i + 1); }}")
            lines.append(f"    lua_setfield(L, -2, \"{f}\");")
        else:
            lines.append(f"    {push(t, 'v.' + f, types)}; lua_setfield(L, -2, \"{f}\");")
    lines.append("}")
    return "\n".join(lines) + "\n"


def struct_checker(name: str, types: Types) -> str:
    """Reads a table into the struct: a field not given keeps its value. A key
    the struct does not have, or a value its field cannot hold, raises, as a
    registered component's does (BUG-0240): a misspelt field changed nothing
    and the call said it had."""
    keys = [f for t, f, arr in types.structs[name] if f != "struct_size" and not f.startswith("reserved")]
    key_list = ", ".join(f'"{k}"' for k in keys)
    lines = [f"[[maybe_unused]] static void check_{name}(lua_State* L, int idx, {name}& v) {{",
             "    luaL_checktype(L, idx, LUA_TTABLE);",
             f"    static const char* const kKeys[] = {{{key_list}}};",
             f'    luaeng::checkKeys(L, idx, "{name}", kKeys, sizeof kKeys / sizeof kKeys[0]);']
    for t, f, arr in types.structs[name]:
        if f == "struct_size":
            lines.append(f"    v.struct_size = (uint32_t)sizeof({name});")
            continue
        if f.startswith("reserved"):
            continue
        get = f'lua_getfield(L, idx, "{f}")'
        if arr and t == "char":
            lines.append(f"    if ({get} != LUA_TNIL) luaeng::checkText(L, \"{f}\", v.{f}, sizeof(v.{f}));")
        elif arr:   # {a, b, c, ...}: the values given; the rest keep theirs
            conv = (f"luaeng::checkInt<{t}>(L, \"{f}\")" if t in types.ints
                    else f"({t})luaeng::checkFloat(L, lua_gettop(L))")
            lines.append(f"    if ({get} != LUA_TNIL) {{ luaL_checktype(L, -1, LUA_TTABLE);"
                         f" if (lua_rawlen(L, -1) > {arr}) luaL_error(L, \"'{f}' holds at most {arr} values\");"
                         f" for (int i = 0; i < {arr}; ++i) {{ if (lua_rawgeti(L, -1, i + 1) != LUA_TNIL)"
                         f" v.{f}[i] = {conv}; lua_pop(L, 1); }} }}")
        elif t in types.ints:
            lines.append(f"    if ({get} != LUA_TNIL) v.{f} = luaeng::checkInt<{t}>(L, \"{f}\");")
        elif t in FLOATS:
            lines.append(f"    if ({get} != LUA_TNIL) v.{f} = ({t})luaeng::checkFloat(L, lua_gettop(L));")
        elif t == "EngBool":
            lines.append(f"    if ({get} != LUA_TNIL) v.{f} = luaeng::checkBool(L, \"{f}\") ? ENG_TRUE : ENG_FALSE;")
        elif t == "EngVec3":
            lines.append(f"    if ({get} != LUA_TNIL) v.{f} = luaeng::checkVec3(L, lua_gettop(L));")
        elif t == "EngQuat":
            lines.append(f"    if ({get} != LUA_TNIL) v.{f} = luaeng::checkQuat(L, lua_gettop(L));")
        elif t in types.structs:
            lines.append(f"    if ({get} != LUA_TNIL) check_{t}(L, lua_gettop(L), v.{f});")
        else:
            raise Unsupported(f"{name}.{f} is {t}")
        lines.append("    lua_pop(L, 1);")
    lines.append("}")
    return "\n".join(lines) + "\n"


def list_errors(decls: list[str]) -> list[str]:
    """Where the guide's table and the headers disagree."""
    text = GUIDE.read_text(encoding="utf-8") if GUIDE.exists() else ""
    m = re.search(r"^## By area\n(.*?)(?=^## )", text, re.S | re.M)
    if not m:
        return [f"{GUIDE.relative_to(REPO)} has no '## By area' table: the list of what each language can do"]
    lua, c_only = set(), set()
    for row in m.group(1).splitlines():
        if not row.startswith("|"):
            continue
        cells = row.split("|")
        names = re.findall(r"`([a-zA-Z]\w*)", cells[2] if len(cells) > 2 else "")
        (c_only if cells[1].strip() == "C only" else lua).update(names)
    want_lua = {lua_name(n) for n in decls if n not in EXCLUDED} | set(LUA_ONLY)
    guide = GUIDE.relative_to(REPO)
    manual = MANUAL_SRC.read_text(encoding="utf-8") if MANUAL_SRC.exists() else ""
    table = re.search(r"kManual\[\] = \{(.*?)\};", manual, re.S)
    registered = set(re.findall(r'\{"(\w+)",', table.group(1))) if table else set()
    errors = [f"{n} is LUA_ONLY but not in src/capi/eng_lua.cpp's kManual" for n in sorted(set(LUA_ONLY) - registered)]
    errors += [f"src/capi/eng_lua.cpp's kManual registers {n}, which is neither MANUAL nor LUA_ONLY"
               for n in sorted(registered - {lua_name(n) for n in MANUAL} - set(LUA_ONLY))]
    errors += [f"eng.{n} is not in {guide}'s By area table" for n in sorted(want_lua - lua)]
    errors += [f"{guide}'s By area table names {n}, which a script does not have" for n in sorted(lua - want_lua)]
    errors += [f"{n} is EXCLUDED but not in {guide}'s C only row" for n in sorted(set(EXCLUDED) - c_only)]
    errors += [f"{guide}'s C only row names {n}, which is not EXCLUDED" for n in sorted(c_only - set(EXCLUDED))]
    return errors


def generate() -> tuple[str, list[str]]:
    types = Types()
    decls = gen_eng_client.declarations()
    names = {n for _, n, _ in decls}
    errors = []
    for table, what in ((EXCLUDED, "EXCLUDED"), (MANUAL, "MANUAL")):
        for n in table:
            if n not in names:
                errors.append(f"{what} names {n}, which no header declares")
    both = set(EXCLUDED) & set(MANUAL)
    if both:
        errors.append(f"both EXCLUDED and MANUAL: {', '.join(sorted(both))}")
    manual_text = MANUAL_SRC.read_text(encoding="utf-8") if MANUAL_SRC.exists() else ""
    wrappers, regs = [], []
    for ret, name, params in decls:
        if name in EXCLUDED:
            continue
        if name in MANUAL:
            if f"ENG_LUA_MANUAL({name})" not in manual_text:
                errors.append(f"{name} is MANUAL but src/capi/eng_lua.cpp has no ENG_LUA_MANUAL({name})")
            continue
        try:
            wrappers.append(wrapper(ret, name, params, types))
        except Unsupported as e:
            errors.append(f"{name}: cannot be generated ({e}); bind it by hand (MANUAL in "
                          f"scripts/gen_lua_eng.py and ENG_LUA_MANUAL in src/capi/eng_lua.cpp) "
                          f"or exclude it with the reason (EXCLUDED)")
            continue
        regs.append(f'    {{"{lua_name(name)}", l_{name}}},')
    errors += list_errors([n for _, n, _ in decls])
    simple = sorted(n for n in types.structs if types.simple_struct(n))
    # Nested structs first: a reader or writer calls the ones of its fields.
    order: list[str] = []
    def visit(n: str) -> None:
        if n in order:
            return
        for t, _f, _a in types.structs[n]:
            if t in types.structs and t != n:
                visit(t)
        order.append(n)
    for n in simple:
        visit(n)
    pushers = [struct_pusher(n, types) + struct_checker(n, types) for n in order]
    consts = [f'    {{"{n[4:]}", (lua_Integer){v}}},' for n, v in types.consts]
    # The engine's components a script reads and writes as tables, by their
    # C API struct: "core.Transform" is EngTransform (eng_components.h).
    core = []
    for n in ["EngTransform"] + sorted(types.component_structs):
        if n in types.structs and types.simple_struct(n):
            core.append(f'    {{"core.{n[3:]}", (uint32_t)sizeof({n}), '
                        f'[](lua_State* L, const void* p) {{ push_{n}(L, *static_cast<const {n}*>(p)); }}, '
                        f'[](lua_State* L, int idx, void* p) {{ check_{n}(L, idx, *static_cast<{n}*>(p)); }}}},')
    text = ("// GENERATED by scripts/gen_lua_eng.py from include/eng/*.h: do not edit.\n"
            "// Included by src/capi/eng_lua.cpp: the C API functions a script reaches as\n"
            f"// they are ({len(regs)}), the structs they return, and every ENG_* constant.\n"
            f"// By hand in eng_lua.cpp: {len(MANUAL)}. Excluded, with reasons: {len(EXCLUDED)}.\n\n"
            + "\n".join(pushers) + "\n" + "\n".join(wrappers)
            + "\nstatic const luaL_Reg kGenerated[] = {\n" + "\n".join(regs) + "\n    {nullptr, nullptr}\n};\n"
            + "\nstruct Constant { const char* name; lua_Integer value; };\n"
            + "static const Constant kConstants[] = {\n" + "\n".join(consts) + "\n};\n"
            + "\nstruct CoreComponent { const char* name; uint32_t size; void (*push)(lua_State*, const void*);"
            + " void (*store)(lua_State*, int, void*); };\n"
            + "static const CoreComponent kCoreComponents[] = {\n" + "\n".join(core) + "\n};\n")
    return text, errors


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--check", action="store_true", help="exit 1 if stale or a function is unplaced")
    a = ap.parse_args()
    text, errors = generate()
    for e in errors:
        print(f"gen_lua_eng: {e}", file=sys.stderr)
    if errors:
        return 1
    if a.check:
        if not OUT.exists() or OUT.read_text(encoding="utf-8") != text:
            print(f"gen_lua_eng: {OUT.relative_to(REPO)} is stale: run python3 scripts/gen_lua_eng.py",
                  file=sys.stderr)
            return 1
        return 0
    OUT.write_text(text, encoding="utf-8")
    n = text.count("static int l_")
    print(f"gen_lua_eng: {n} generated, {len(MANUAL)} by hand, {len(EXCLUDED)} excluded")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
