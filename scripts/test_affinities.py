"""Check affinity rules and optionally load the real plugin before the Ragexe CRT.

python scripts/test_affinities.py
python scripts/test_affinities.py --startup --client "path/to/client/dependency/dlls"

The startup fixture is a COPY whose loader exits immediately after plugin init.
It never enters the game, opens a login connection, or runs exe static constructors.
"""
import argparse
import ctypes
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import build


def rules(out):
    source = out / "rules.cpp"
    header = (build.PLUGINS / "Affinities/AffinityRules.h").as_posix()
    source.write_text(r'''
#include "HEADER"
#include <cassert>
int main() {
  using namespace affinity;
  for (int i = 0; i < 6; ++i) assert(Slot(Mask(i)) == i);
  assert(Slot(0) == -1 && Slot(AllSlots) == -1 && Slot(0x8000) == -1);
  assert(Mask(-1) == 0 && Mask(6) == 0);
  unsigned char packet[14] = {};
  std::uint16_t opcode = 0x141;
  std::uint32_t tag = 0x41464653, guard = 0xA6060001;
  std::memcpy(packet, &opcode, 2); std::memcpy(packet + 2, &tag, 4);
  std::memcpy(packet + 6, &guard, 4);
  for (std::uint32_t count = 0; count <= 8; ++count) {
    std::memcpy(packet + 10, &count, 4);
    assert(ReadUnlock(packet) == (count >= 3 && count <= 6 ? int(count) : 0));
  }
  packet[6] ^= 1; assert(ReadUnlock(packet) == 0);
  packet[2] ^= 1; assert(ReadUnlock(packet) == -1);
  assert(Clamp(-1,0,10) == 0 && Clamp(20,0,10) == 10);
  return 0;
}
'''.replace("HEADER", header), encoding="utf-8")
    tc = build.build_exe.find_toolchain(None)
    config = json.loads((build.RODECOMP / "data/compile.json").read_text(encoding="utf-8"))
    env = dict(tc.env)
    for key, value in config["env"].items():
        env[key] = tc.expand(value)
    tc.env["LIB"] = tc.lib_env()
    objects = build.compile_sources(tc, env, [*build.compile_flags(tc, config), "/UNDEBUG"], [source], out)
    exe = out / "rules.exe"
    result = tc.run("link.exe", ["/nologo", "/MACHINE:X86", "/SUBSYSTEM:CONSOLE", f"/OUT:{tc.path(exe)}", *map(tc.path, objects)])
    if result.returncode:
        raise RuntimeError(result.stdout)
    subprocess.run([str(exe)], check=True)
    print("PASS: slot masks, guarded unlock packets and malformed input bounds")
    root = build.PLUGINS / "Affinities"
    expected = 'R"lua(\n' + (root / "HudQuery.lua").read_text() + '\n)lua"\n'
    if (root / "HudQuery.inc").read_text() != expected:
        raise RuntimeError("HudQuery.inc is not synchronized with HudQuery.lua")


def startup(out, client, product=None, plugin_product=None, expect_loaded=True, extra_plugins=()):
    import pefile
    fixture = out / "startup"
    (fixture / "plugins").mkdir(parents=True, exist_ok=True)
    product = Path(product) if product else build.ROOT / "build"
    plugin_product = Path(plugin_product) if plugin_product else product
    executable = product / "exe/Ragexe.exe"
    pe = pefile.PE(str(executable))
    imports = {i.name: i.address for d in pe.DIRECTORY_ENTRY_IMPORT for i in d.imports}
    exit_address = imports[b"ExitProcess"]
    data = bytearray(executable.read_bytes())
    entry = pe.get_offset_from_rva(pe.OPTIONAL_HEADER.AddressOfEntryPoint)
    if data[entry + 0x21] != 0xE9:
        raise RuntimeError("Unexpected plugin-loader entry stub")
    data[entry + 0x21:entry + 0x29] = b"\x6a\x00\xff\x15" + struct.pack("<I", exit_address)
    (fixture / "Ragexe.exe").write_bytes(data)
    shutil.copy2(product / "RoPluginHost.dll", fixture)
    for suffix in (".dll", ".plugin"):
        shutil.copy2(plugin_product / f"plugins/Affinities{suffix}", fixture / "plugins")
        for name in extra_plugins:
            shutil.copy2(product / f"plugins/{name}{suffix}", fixture / "plugins")
    # Copy only the executable's named non-system dependencies, never anticheat or proxy DLLs.
    pending = [descriptor.dll.decode("ascii") for descriptor in pe.DIRECTORY_ENTRY_IMPORT]
    seen = set()
    while pending:
        name = pending.pop()
        if name.lower() in seen:
            continue
        seen.add(name.lower())
        dependency = client / name
        if dependency.is_file():
            shutil.copy2(dependency, fixture / dependency.name)
            dependency_pe = pefile.PE(str(dependency))
            if dependency_pe.FILE_HEADER.Machine != 0x14C:
                raise RuntimeError(f"Dependency is not x86: {dependency}")
            pending.extend(d.dll.decode("ascii") for d in getattr(dependency_pe, "DIRECTORY_ENTRY_IMPORT", []))
    log = fixture / "RoPluginHost.log"
    log.unlink(missing_ok=True)
    previous = ctypes.windll.kernel32.SetErrorMode(0x8003)
    try:
        result = subprocess.run([str(fixture / "Ragexe.exe")], cwd=fixture, timeout=20)
    finally:
        ctypes.windll.kernel32.SetErrorMode(previous)
    if result.returncode:
        raise RuntimeError(f"Startup fixture exit code {result.returncode:#x}")
    text = log.read_text(encoding="utf-8", errors="replace")
    print(text)
    if expect_loaded:
        if "Affinities 0.1.0: loaded" not in text or "six slots ready" not in text:
            raise RuntimeError("Affinities did not initialize against the rebuilt exe")
        print("PASS: real Affinities.dll initialized all hooks before the Ragexe CRT")
    else:
        if "item ABI mismatch" not in text or "six slots ready" in text:
            raise RuntimeError("Host did not reject the incompatible plugin before init")
        print("PASS: incompatible plugin rejected before initialization")


def lua_settings(out):
    sys.path.insert(0, str(out / "python-deps"))
    from lupa.lua51 import LuaRuntime
    lua = LuaRuntime(unpack_returned_tuples=True)
    source = (build.PLUGINS / "Affinities/HudQuery.lua").read_text()
    lua.execute(source)
    query = lua.globals().RoAffinitiesQuery
    assert query(0, 280) == (54, 3, 0, 0, "")
    assert query(1, 280)[:2] == (43, 20)
    assert query(6, 280)[:2] == (213, 20)
    lua.execute('AffinityHUD = {height=90, slot_image="frame.bmp", locked_image="lock.bmp", title="Custom", slots={[4]={x=10,y=40}}}')
    assert query(0, 280)[0] == 90
    assert query(-1, 280)[4] == "lock.bmp"
    assert query(-2, 280)[4] == "frame.bmp"
    assert query(-3, 280)[4] == "Custom"
    assert query(4, 280)[:2] == (10, 40)
    lua.execute('AffinityHUD.height=0/0; AffinityHUD.slot_image={}; AffinityHUD.slots[1]=false')
    assert query(0, 280)[0] == 54
    assert query(-2, 280)[4] == ""
    lua.execute('function WAffinityHUD(i,w) return 1,2,3,4,"legacy.bmp" end')
    assert query(1, 280) == (1, 2, 3, 4, "legacy.bmp")
    lua.execute('function WAffinityHUD(i,w) error("bad custom settings") end')
    assert query(0, 280)[0] == 54
    print("PASS: Lua 5.1 defaults, six positions, custom frames/title, malformed settings and legacy WAffinityHUD")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--startup", action="store_true")
    parser.add_argument("--client", type=Path)
    parser.add_argument("--lua", action="store_true", help="test with lupa.lua51 (install into build/tests/affinities/python-deps)")
    args = parser.parse_args()
    out = build.ROOT / "build/tests/affinities"
    out.mkdir(parents=True, exist_ok=True)
    rules(out)
    if args.lua:
        lua_settings(out)
    if args.startup:
        if not args.client:
            parser.error("--startup requires --client for the exe's dependency DLLs")
        startup(out, args.client)


if __name__ == "__main__":
    main()
