// Put in front of Lua's own files: its functions that start programs can't, and the calls aren't in our binary.
// (The sandbox takes them away from scripts as well.)
#pragma once
#define l_system(cmd) ((cmd) == NULL ? 0 : -1)
#define l_popen(L, c, m) ((void)(L), (void)(c), (void)(m), (FILE*)NULL)
#define l_pclose(L, file) ((void)(L), (void)(file), -1)
