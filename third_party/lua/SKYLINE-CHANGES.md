# Changes to Lua 5.4.7

The files here are Lua's own, except for this line. Make the change again after an update.

- `lgc.c`, `GCTM`: `L->allowhook = 1` instead of `0`. Lua turns hooks off while a finalizer (`__gc`) runs, so an endless loop
  in one could not be stopped by the script time limit (`OnCount` in `src/lua/scripting.cpp`). `1` instead of leaving it
  alone: a finalizer can also run from inside the hook, while the time limit's error is being raised, where hooks are off.
