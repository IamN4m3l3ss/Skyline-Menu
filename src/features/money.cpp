#include "features/money.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/mem.h"
#include "game/title.h"
#include "menu/menu.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace features {

// Method and addresses from Kerosene src/wallet.cpp (MIT, ACDevkit; it credits KillianG/gta6-mod-sdk and VISE for the
// inventory walk and worldsmith for the payment route), for this build. Our own code; every function is byte-checked
// (shipped and live) before use, else the feature is unavailable. Cash lives on "currency_cash" inventory items in
// three containers (wallet, bank, stash). The wallet is filled through the game's own payment call (it makes the
// item if there is none; the game caps pocket cash at $20,000). The bank has no such call: its first cash item's
// int64 quantity is written after every item passed its checks, then read back through the game's bank getter.
constexpr uint32_t kCashItem = 0x7C407083;  // joaat("currency_cash")

// The game's bank balance (title+0xB7C940) is the cash in two containers added together (read 2026-12-19: a deposit
// can land in the second, which we didn't search).
constexpr uint32_t kBankBucket = 0x545AA73A, kBankBucket2 = 0x3CC9BCDC;
constexpr uint32_t kPayReason = 0xBC9403C8;
constexpr int64_t kWalletCap = 20000, kBankCap = 999999999;
using BalanceFn = int64_t (GAMECALL*)();
using ReadyFn = uint32_t (GAMECALL*)(uint32_t id, uint64_t storage);
using CurrencyDefFn = void* (GAMECALL*)(uint32_t hash);
using ForEachFn = void (GAMECALL*)(uint64_t owner, void* def, void* callback);
using ItemLookupFn = uint64_t (GAMECALL*)(uint64_t items, uint16_t count, uint32_t type, uint32_t variant);
using HudFn = void (GAMECALL*)(int64_t total, int64_t cash, int64_t stash, int64_t bank);
using EntityFn = uint64_t (GAMECALL*)(uint32_t handle);
using PedEntityFn = uint64_t (GAMECALL*)(const void* ref16);
using InvCashFn = int64_t (GAMECALL*)(uint64_t inventory);
using PayFn = void (GAMECALL*)(uint64_t query, uint32_t* tx, uint32_t item, int64_t amount, uint32_t reason, const uint8_t* flags);

static struct {
    BalanceFn bank, stash, cash, total;
    ReadyFn ready;
    CurrencyDefFn currencyDef;
    ForEachFn forEach;
    ItemLookupFn lookup;
    HudFn hud;
    EntityFn entity;
    PedEntityFn pedEntity;
    InvCashFn invCash;
    PayFn pay;
    uintptr_t copy16, noop, noTx, playerInfo;
} g_m{};

// Recorder (2026-12-19): logs what the game passes when it moves money (an ATM deposit), so the bank can use the same
// transaction.
static int32_t g_recSlots[2] = {-1, -1};
static std::atomic<int> g_recLeft{60};
static std::string Hex16(uint64_t p) {
    uint8_t b[16] = {};
    if (!p || !mem::Read(p, b, 16))
        return "-";
    char o[40];
    for (int i = 0; i < 16; ++i)
        std::snprintf(o + 2 * i, 3, "%02x", b[i]);
    return o;
}
static void OnRec(void* user, host::Regs* r) {
    if (g_recLeft.fetch_sub(1) <= 0)
        return;
    uint64_t ret = 0, a5 = 0, a6 = 0, a7 = 0, a8 = 0;
    mem::Rd(r->rsp, ret);
    a5 = r->Stack(4), a6 = r->Stack(5), a7 = r->Stack(6), a8 = r->Stack(7);
    LOG_I("money rec %s: ret %s rcx %llx rdx %llx r8 %llx r9 %llx a5 %llx a6 %llx a7 %llx a8 %llx | [r8] %s [r9] %s [a5] %s [a7] %s",
          user ? "transaction" : "transfer", mem::Describe(ret).c_str(), (unsigned long long)r->rcx, (unsigned long long)r->rdx,
          (unsigned long long)r->r8, (unsigned long long)r->r9, (unsigned long long)a5, (unsigned long long)a6, (unsigned long long)a7,
          (unsigned long long)a8, Hex16(r->r8).c_str(), Hex16(r->r9).c_str(), Hex16(a5).c_str(), Hex16(a7).c_str());
}
// Dev builds: logs the game's own inventory transfers / transactions (an ATM deposit, a purchase), to copy them.
[[maybe_unused]] static void MoneyRecorderStart() {
    const addr::Address* as[2] = {&addr::inventory_transfer, &addr::inventory_transaction};
    for (int i = 0; i < 2; ++i) {
        std::string err;
        g_recSlots[i] = core::Hook(*as[i], i ? "inventory transaction" : "inventory transfer", OnRec, reinterpret_cast<void*>(uintptr_t(i)), err);
        if (g_recSlots[i] < 0)
            LOG_W("money rec: not hooked: %s", err.c_str());
    }
    LOG_I("money rec: hooks %d %d", g_recSlots[0], g_recSlots[1]);
}
void MoneyRecorderStop() {
    for (int32_t& s : g_recSlots)
        core::Unhook(s);
}

void LocateMoney() {
    using namespace addr;
    if (!Need({&hud_money_changed, &money_bank, &money_stash, &money_cash, &money_total, &inventory_ready, &currency_definition,
               &inventory_for_each, &inventory_item_lookup, &callback_copy, &callback_destroy, &entity_from_handle, &ped_entity,
               &money_in_inventory, &money_pay, &no_transaction, &player_entity}, g_moneyWhy)) {
        LOG_W("features: money unavailable: %s", g_moneyWhy.c_str());
        return;
    }
    g_m.hud = hud_money_changed.as<HudFn>();
    g_m.bank = money_bank.as<BalanceFn>();
    g_m.stash = money_stash.as<BalanceFn>();
    g_m.cash = money_cash.as<BalanceFn>();
    g_m.total = money_total.as<BalanceFn>();
    g_m.ready = inventory_ready.as<ReadyFn>();
    g_m.currencyDef = currency_definition.as<CurrencyDefFn>();
    g_m.forEach = inventory_for_each.as<ForEachFn>();
    g_m.lookup = inventory_item_lookup.as<ItemLookupFn>();
    g_m.copy16 = callback_copy.at;
    g_m.noop = callback_destroy.at;
    g_m.entity = entity_from_handle.as<EntityFn>();
    g_m.pedEntity = ped_entity.as<PedEntityFn>();
    g_m.invCash = money_in_inventory.as<InvCashFn>();
    g_m.pay = money_pay.as<PayFn>();
    g_m.noTx = no_transaction.at;
    g_m.playerInfo = player_entity.at;
    g_money = true;
    g_moneyWhy.clear();
#if SKYLINE_DEV
    MoneyRecorderStart();
#endif
    LOG_I("features: money ready");
}

static void MoneyHud() {
    g_m.hud(g_m.total(), g_m.cash(), g_m.stash(), g_m.bank());
}

// Wallet: pay the player's own inventory through the game's transaction call; it books on its own time.
static struct WalletJob { bool on = false; int64_t before = 0; int frames = 0; } g_wallet;

void FillWallet(Handle ped) {
    if (!g_money || g_wallet.on)
        return;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_m.pedEntity(&ref);
    uint32_t handle = 0;
    if (!ent || !Rd(ent + 0x9C, handle) || !handle) {
        menu::Notify("No player character right now");
        return;
    }
    uint64_t inv = g_m.entity(handle), query = 0, storage = 0;
    uint32_t id = 0, none = 0;
    if (!inv || !Rd(inv + 0x0C, id) || !Rd(inv + 0x10, storage) || !Rd(inv + 0x198, query) || !query ||
        !Rd(g_m.noTx, none)) {
        menu::Notify("Your wallet isn't ready yet");
        return;
    }
    int64_t before = g_m.invCash(inv);
    if (before < 0 || before > 2000000000LL) {
        LOG_W("features: wallet reads %lld: not touched", (long long)before);
        return;
    }
    if (before >= kWalletCap) {
        menu::Notify("Your wallet is already full ($20,000 is the game's limit)");
        return;
    }
    if (!g_m.ready(id, storage)) {
        menu::Notify("Your wallet isn't ready yet");
        return;
    }
    uint32_t tx = none;
    const uint8_t flags = 0;
    g_m.pay(query, &tx, kCashItem, kWalletCap - before, kPayReason, &flags);
    LOG_I("features: wallet: paid %lld (had %lld), transaction %s", (long long)(kWalletCap - before), (long long)before,
          tx != none ? "made" : "refused");
    if (tx == none) {
        menu::Notify("The game didn't take the payment");
        return;
    }
    g_wallet = WalletJob{true, before, 0};
}

void WalletStep(Handle ped) {
    if (!g_wallet.on || ++g_wallet.frames % 6)
        return;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_m.pedEntity(&ref);
    uint32_t handle = 0;
    uint64_t inv = ent && Rd(ent + 0x9C, handle) && handle ? g_m.entity(handle) : 0;
    int64_t now = inv ? g_m.invCash(inv) : -1;
    if (now > g_wallet.before) {
        g_wallet.on = false;
        MoneyHud();
        LOG_I("features: wallet %lld -> %lld after %d frames", (long long)g_wallet.before, (long long)now, g_wallet.frames);
        menu::Notify("Wallet: $" + std::to_string(now));
    } else if (g_wallet.frames > 120) {
        g_wallet.on = false;
        LOG_W("features: wallet payment made but cash stayed %lld", (long long)now);
        menu::Notify("The game took the payment, but the cash didn't go up");
    }
}

// Bank: find the cash items in the player's bank container with the game's own walk.
struct CashScan {
    ItemLookupFn lookup;
    uint32_t count;
    uint64_t items[8];
};

// The game's in-place callback object: payload at the start, then invoke / copy / destroy at +0x50/+0x58/+0x60.
struct alignas(16) GameCallback {
    void* payload[10];
    void* invoke;
    void* copy;
    void* destroy;
};

static_assert(offsetof(GameCallback, invoke) == 0x50 && offsetof(GameCallback, destroy) == 0x60);

static uint32_t GAMECALL CollectCash(void* payload, uint64_t element, uint32_t variant) {  // called by the game: its calling convention
    CashScan* scan = *static_cast<CashScan**>(payload);
    uint64_t list = 0;
    uint16_t count = 0;
    if (!Rd(element + 0x08, list) || !Rd(element + 0x10, count))
        return 1;
    uint64_t item = scan->lookup(list, count, kCashItem, variant);
    if (item && scan->count < 8)
        scan->items[scan->count++] = item;
    return 1;  // keep going
}

// Set (absolute) or add to the bank. Returns a message for the menu.
static std::string BankChangeInner(bool absolute, int64_t v) {
    // Off (2026-12-19): writing the stacks changes the number the getter reads, but the game ignores it for spending and
    // deposits (owner). Bank changes must go through the game's own transfer: being worked out (money rec).
    if (true)
        return "Bank changes are off until they go through the game's own deposit";
    if (!g_money)
        return "Money is unavailable: " + g_moneyWhy;
    uint64_t info = 0;
    uint32_t handle = 0;
    if (!Rd(g_m.playerInfo, info) || !info || !Rd(info + 0x9C, handle) || !handle)
        return "No player character right now";
    uint64_t ped = g_m.entity(handle), storage = 0;
    uint32_t id = 0;
    if (!ped || !Rd(ped + 0x0C, id) || !Rd(ped + 0x10, storage) || !g_m.ready(id, storage))
        return "Your bank isn't ready yet";
    CashScan scan{g_m.lookup, 0, {}};
    int defs = 0;
    for (uint32_t bucket : {kBankBucket, kBankBucket2}) {  // as the game's bank getter: both containers
        void* def = g_m.currencyDef(bucket);
        if (!def)
            continue;
        ++defs;
        GameCallback cb{};
        cb.payload[0] = &scan;
        cb.invoke = reinterpret_cast<void*>(&CollectCash);
        cb.copy = reinterpret_cast<void*>(g_m.copy16);
        cb.destroy = reinterpret_cast<void*>(g_m.noop);
        g_m.forEach(ped, def, &cb);
    }
    if (!defs)
        return "The game doesn't know the bank container";
    if (!scan.count)
        return "No bank money found";
    int64_t q[8] = {}, sum = 0;
    for (uint32_t k = 0; k < scan.count; ++k) {
        uint64_t idef = 0;
        uint32_t type = 0;
        if (!Rd(scan.items[k] + 0x38, idef) || !idef || !Rd(idef + 0x08, type) || type != kCashItem ||
            !Rd(scan.items[k] + 0x18, q[k]) || q[k] < 0 || q[k] > 1000000000000LL) {
            LOG_W("features: bank: item %u failed its checks (type %08X): nothing written", k, type);
            return "A bank item didn't look right: nothing changed";
        }
        sum += q[k];
    }
    int64_t now = g_m.bank();
    int64_t target = std::min(absolute ? v : now + v, kBankCap);
    if (target < 1)
        return "The bank has to keep at least $1";
    int64_t nq[8];
    std::copy(q, q + 8, nq);
    int64_t delta = target - now;
    if (delta >= 0) {
        nq[0] += delta;
    } else {  // take from the first stack first (where adds go), each keeps at least 1
        int64_t cut = -delta;
        for (int k = 0; k < int(scan.count) && cut > 0; ++k) {
            int64_t take = std::min(nq[k] - 1, cut);
            if (take > 0) {
                nq[k] -= take;
                cut -= take;
            }
        }
        if (cut > 0)
            return "Can't lower the bank that far";
    }
    for (uint32_t k = 0; k < scan.count; ++k)
        if (nq[k] != q[k] && !Wr(scan.items[k] + 0x18, nq[k])) {
            LOG_E("features: bank: write to item %u failed", k);
            return "The write failed";
        }
    for (uint32_t k = 0; k < scan.count; ++k)
        LOG_I("features: bank: stack %u at %llx: %lld -> %lld", k, (unsigned long long)scan.items[k], (long long)q[k], (long long)nq[k]);
    int64_t after = g_m.bank();
    LOG_I("features: bank %s %lld: %u item(s), sum %lld, game %lld -> %lld (target %lld)", absolute ? "set" : "add",
          (long long)v, scan.count, (long long)sum, (long long)now, (long long)after, (long long)target);
    if (after != target)
        return "The bank reads $" + std::to_string(after) + ", not $" + std::to_string(target);
    // The HUD's "money changed" message, with the four getters, as the game posts it (title+0xB7C840 and
    // title+0x3325990). Kerosene saw the screen show about double after a bank change: the values are logged.
    int64_t tot = g_m.total(), cash = g_m.cash(), stash = g_m.stash();
    MoneyHud();
    LOG_I("features: bank: HUD message posted (total %lld, cash %lld, stash %lld, bank %lld)", (long long)tot,
          (long long)cash, (long long)stash, (long long)after);
    return "Bank: $" + std::to_string(after);
}

static std::string BankChange(bool absolute, int64_t v) {
    std::string m = BankChangeInner(absolute, v);
    LOG_I("features: bank %s %lld: %s", absolute ? "set" : "add", (long long)v, m.c_str());
    return m;
}

static std::atomic<int> g_bankMode{0};  // 0 add, 1 set to

void BuildBankMenu(int page) {
    std::string na = g_money ? "" : " Unavailable: " + g_moneyWhy + ".";
    auto apply = [](int64_t v) {
        bool set = g_bankMode.load() == 1;
        Post([set, v] { menu::Notify(BankChange(set, v)); });
    };
    menu::AddList(page, "Do", std::string() + na, &g_bankMode, {"Add", "Set To"}).noSave = true;
    menu::AddInput(page, "Custom Amount", std::string() + na, kBankCap, "$", [apply](long long v) { apply(v); });
    menu::AddDivider(page, "Amounts");
    const std::pair<const char*, int64_t> presets[] = {{"$10,000", 10000},           {"$100,000", 100000},
                                                       {"$1,000,000", 1000000},     {"$10,000,000", 10000000},
                                                       {"$100,000,000", 100000000}, {"$999,999,999 (Max)", kBankCap}};
    for (auto [label, v] : presets)
        menu::AddAction(page, label, na, [apply, v] { apply(v); });
}

}  // namespace features
