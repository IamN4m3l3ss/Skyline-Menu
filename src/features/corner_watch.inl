// Part of speedo.cpp (and of its test, dev/tests/corner/watch.cpp): what the speedometer has to stay clear of.

struct InTheWay {
    corner::Box box;    // 0..1 of the picture; nothing: x1 = 0
    bool call = false;  // a call's card: up, not aside
};

struct CornerWatch {
    struct Seen {
        corner::Box box;
        double at = -10;
        bool on = false;
    } kinds[2];  // by corner::Kind
    double quietAt = -10, lookedAt = -10;
    bool up = false;

    // quiet: a wheel or one's own phone is open. shown: corner::Shown.
    template <class F> InTheWay Look(double now, bool quiet, bool call, F&& shown) {
        if (quiet)
            quietAt = now;
        if (now - lookedAt >= 0.05) {  // some 40 guarded reads: 20 times a second will do
            lookedAt = now;
            for (int k = 0; k < 2; ++k) {
                if (k == corner::kButtons && now - quietAt <= 0.3)
                    continue;
                Seen& s = kinds[k];
                if (corner::Box b; shown(corner::Kind(k), b))
                    s = {b, now, true};
                else if (now - s.at >= 0.25)
                    s.on = false;
            }
        }
        const Seen &cards = kinds[corner::kCards], &buttons = kinds[corner::kButtons];
        up = cards.on && (call || up);  // its card outlives the call: it stays up until that is gone
        if (!cards.on && !buttons.on)
            return {};
        if (!cards.on || !buttons.on)
            return {cards.on ? cards.box : buttons.box, up};
        const corner::Box &a = cards.box, &b = buttons.box;
        return {{std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)}, up};
    }
};
