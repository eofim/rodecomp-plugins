# IgnoreErrors

Targets the rebuilt rodecomp Ragexe, with its plugin loader and exported functions.
Enable the plugin in ro-plugins, open its settings and select any combination of
the five switches under **IGNORE ERRORS**. Save and restart the client. All five
switches default to off. Alternatively copy `IgnoreErrors.ini.example` next to
`IgnoreErrors.dll` as `IgnoreErrors.ini`, then set individual keys to `1`.

| Switch | Popups suppressed and reported in local game chat |
| --- | --- |
| IgnoreRsrcErr | Common ShowErrorDialog resource/error paths, excluding palette errors |
| IgnorePalErr | CPaletteRes missing-file messages, independently of IgnoreRsrcErr |
| IgnoreLuaErr | LuaScript::Error, CLuaInstance execution/loading errors and Lua error captions |
| IgnoreQuestErr | Not found Quest Info messages |
| IgnoreEntryQueueErr | EntryQueue.bex Load Failed messages |

The resource switch affects the common error handler, including non-resource
errors that use it, as in WARP. This only suppresses dialogs; it does not repair
missing files, turn failed loads into successful loads, or prevent crashes.
Messages appear as `[IgnoreErrors/Resource] ResourceError : Can't find file ...`
in the game's chat tabs, without being sent to the server or other players.
Before chat exists, up to 64 notices wait in a bounded queue. Delivery runs on
the UI thread, at most four notices every 250 ms. Identical messages within five
seconds are suppressed to prevent flooding; queue overflow produces a count.
These notices are no longer sent to OutputDebugStringA. Script-requested dialogs
using CLuaInstance::LuaMessageBox remain visible.

The plugin intercepts only Ragexe's MessageBoxA import. Caller ranges come from
the rebuilt executable's export table, without WARP addresses or byte patterns.
The original rendering preparation, Lua stack cleanup, file cleanup and error
returns still execute. RoDiagnostics cooperates through an optional export so
its replaced common error dialogs are still logged and respect these switches.
Other plugin DLLs' dialogs remain unaffected.

Build: `python scripts/build.py --no-exe --plugin IgnoreErrors`.
Rebuild RoDiagnostics too when using both plugins.

Behavior references: WARP0716 `Scripts/Patches/IgnoreErrors.qjs` and
`Patches/UI.yml`. WARP patch credits: Shinryo, Andrei Karas (4144), Ai4rei/AN,
X-EcutiOnner and Skylove. This implementation uses the rodecomp source paths
rather than copying WARP's patch code.
