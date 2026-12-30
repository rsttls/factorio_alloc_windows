// Ordered CB_SKIP=3. Check live inputs at the original dispatch point, so
// reconnects, changes in settings, destruction and reuse need no invalidation
// hooks. No reordering, extra work claims or cross-tick pointers.
static int cfg_cb_skip, cb_skip_active;
static uint64_t cb_skipped;

static inline int cb_empty(const uint8_t *v) {
    return fa_read_u64(v) == fa_read_u64(v + 8);
}

// CircuitConnector::signalsChangedShiftRegister and last connection tick.
static inline int cb_quiet(const uint8_t *connector, uint64_t tick) {
    if (tick < 2 || fa_read_u64(connector + 0x140) >= tick - 1) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!connector[9 + i]) continue;
        const uint8_t *net = (const uint8_t *)fa_read_u64(connector + 0x98 + 0x88 * i);
        if (net && net[0x28]) return 0;
    }
    return 1;
}

// Exact update RVAs identify both the Win64 receiver adjustment and the
// extra work that has to be absent. Unknown subclasses always run.
static int cb_try_skip(uint8_t *item, uintptr_t fn, uint64_t tick) {
    const uint8_t *b;
    switch (fn) {
    case 0x286df0: // Decider
    case 0x279230: { // Arithmetic
        b = item - 0x18;
        if (b[0x2b8] || b[0x2d8] || !cb_quiet(b + 0x28, tick)) return 0;
        // A quiet combinator still consumes power. Keep the actual virtual
        // call, including the game's handling of insufficient power.
        const uint8_t *entity = (const uint8_t *)fa_read_u64(b + 8);
        const uint8_t *proto = (const uint8_t *)fa_read_u64(entity + 0x48);
        void *source = (void *)fa_read_u64(entity + 0xb8);
        typedef uint8_t (__cdecl *Consume)(void *, double);
        Consume consume = (Consume)fa_read_u64(*(const uint8_t **)source + 0x48);
        double usage;
        memcpy(&usage, proto + 0x718, sizeof(usage));
        consume(source, usage);
        return 1;
    }
    case 0x2887a0: // DisplayPanel
        return !item[0x28] && cb_quiet(item - 0x148, tick);
    case 0x294dd0: // LogisticContainer
        return !item[0x2e] && cb_quiet(item - 0x158, tick);
    case 0x28e450: case 0x27c600: case 0x2786d0: case 0x2ac7d0:
    case 0x28a240: case 0x27f850: case 0x292830: case 0x2963c0:
        break;
    default: return 0;
    }
    b = item - 0x208;
    if (b[0x11] != 1 || b[0x200] || b[0x1e1]) return 0;
    int wired = !cb_empty(b + 0x98) || !cb_empty(b + 0x120);
    int expected = wired && b[0x1c0] ? 1 + !!b[0x1e0] : 0;
    if (b[0x201] != expected || !cb_quiet(b + 0x20, tick)) return 0;
    // Leave all readers, outstanding pulses, signals and LED decay native.
    if (!cb_empty(b + 0x148)) return 0;
    switch (fn) {
    case 0x28e450: // Inserter
        return !b[0x218] && !b[0x21a] && cb_empty(b + 0x220);
    case 0x27c600: // AssemblingMachine
        return !b[0x220] && !b[0x221] && !b[0x223] && !b[0x224] &&
               !b[0x225] && !b[0x226] && !b[0x251] && cb_empty(b + 0x228);
    case 0x2786d0: // AgriculturalTower
        return !b[0x218] && cb_empty(b + 0x220);
    case 0x2ac7d0: // TransportBelt
        return !b[0x218] && !b[0x224] && cb_empty(b + 0x230);
    case 0x28a240: // Furnace
        return !b[0x218] && !b[0x21a] && !b[0x21b] && !b[0x21c] &&
               !b[0x21d] && cb_empty(b + 0x220);
    case 0x27f850: // AsteroidCollector
        return !b[0x219] && !b[0x21b] && cb_empty(b + 0x238);
    case 0x292830: return !b[0x218]; // Lamp
    case 0x2963c0: return !b[0x219] && !b[0x238]; // MiningDrill
    default: return 0;
    }
}
