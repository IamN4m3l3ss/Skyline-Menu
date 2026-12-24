// Put in front of Lua's own files: os.execute can't start programs, and the call isn't in our binary.
// (The sandbox takes it away from scripts as well.)
#pragma once
#define l_system(cmd) ((cmd) == NULL ? 0 : -1)
