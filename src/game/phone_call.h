#pragma once
// Is a phone call on the screen? The game's scripts keep one call manager; it holds a call object from dialling (or ringing)
// until its "Call Ended" banner is gone, phone in hand or not.

namespace phone_call {

bool Going();  // script tick, every tick: finds the manager once (a slice of the script heap a tick), then only checks it

}  // namespace phone_call
