# Changes to Lua 5.4.7

The files here are Lua's own, except for these lines. Make the changes again after an update. All of them keep the script time
limit (`OnCount` in `src/lua/scripting.cpp`) true: it only counts Lua's own instructions, and Lua turns it off in some places.

- `lgc.c`, `GCTM`: `L->allowhook = 1` instead of `0`. Lua turns hooks off while a finalizer (`__gc`) runs, so an endless loop
  in one could not be stopped. `1` instead of leaving it alone: a finalizer can also run from inside the hook, while the time
  limit's error is being raised, where hooks are off.
- `ldebug.c`, `luaG_errormsg`: `L->allowhook = 1` before the error handler is called, for the same reason: the handler given to
  `xpcall` runs inside the hook when the time limit raised the error.
- `ldebug.c`, `lua.h`: `lua_charge` and `lua_chargelater`. Work inside one of Lua's own functions counts as instructions, so the
  clock is looked at there too. The first can stop the script on the spot, the second at its next instruction (used where an
  error isn't allowed). Too much counted only means one more look at the clock. Used in:
  - `lstrlib.c`: the pattern matcher (every step, sets, `%b`, captures), `lmemfind` (plain searches), `add_s` (`gsub`)
  - `ltablib.c`: `insert`, `remove`, `move`, `concat`, `sort` (`__len` can claim any length)
  - `lbaselib.c`: `collectgarbage`
  - `ltable.c`: `luaH_next` over empty entries, `rehash`; `lvm.c`: `<` and `<=` of strings
- `luaconf.h`: `LUAI_MAXLEN`, 1 MB: the longest string (`lstring.c`, `luaS_createlngstrobj`) and buffer (`lauxlib.c`,
  `newbuffsize`), so that no single step on one takes long. `LUAI_MAXSTACK` 100,000 (was 1,000,000), for the same reason.
- `lstrlib.c`, `str_rep`: repeating nothing gives nothing, without a loop.
