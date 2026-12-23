#pragma once
// Wallet and bank.
#include "game/calls.h"

#include <string>

namespace features {

inline bool g_money = false;
inline std::string g_moneyWhy = "not located yet";

void LocateMoney();
void MoneyRecorderStop();  // features::Shutdown
#if SKYLINE_DEV
std::string MoneyRecArm(int calls);
std::string MoneyInvDump();
std::string BankAddDev(int64_t amount);  // script thread: the player's inventory and its slots  // script thread: log the next `calls` money calls (0 = stop), with the balances now
#endif
uint64_t PlayerInventory();  // script thread; 0 = none right now, or g_money is off
void FillWallet(Handle ped);
void WalletStep(Handle ped);
void BankStep();  // script thread, every frame: the running "add to bank" job
void BuildBankMenu(int page);

}  // namespace features
