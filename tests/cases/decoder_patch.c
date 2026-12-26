// The decoder of FA_CB_OPT finds the fields of the update functions of Factorio 2.0.77 and
// 2.1.23, and refuses a function when one byte of it has another meaning
#include "common.h"
#include "cb_image.h"

typedef struct {
    uint32_t    at;
    uint8_t     value;
    const char *what;
} Change;

// Bytes of the 2.1 function
static const Change changes[] = {
    { 0x41, 0x90, "claims without a lock" },
    { 0x44, 0xb1, "reads instead of claiming" },
    { 0x55, 0x7d, "signed comparison" },
    { 0x38, 0x3c, "size of an output" },
    { 0x51, 0xf9, "start of a claim" },
    { 0x6f, 0x10, "another virtual function" },
    { 0x65, 0xc8, "another argument" },
    { 0x7e, 0xb8, "no finish" },
    { 0x87, 0x09, "two sizes of a claim" },
    { 0x2f, 0x30, "another field for the tick" },
    { 0xea, 0xc3, "returns without a finish" },
    { 0x55, 0x76, "wrong unsigned branch on batch end" },
    { 0x76, 0x76, "off-by-one loop bound" },
    { 0xc6, 0x76, "off-by-one tail loop bound" }
};
enum { CHANGES = sizeof(changes) / sizeof(changes[0]), UNCHANGED = 0xffff };

static void WINAPI never_called(void) { CHECK(0, "code of the image runs"); }

static FaTestCb decode(const CbVersion *v, uint32_t at, uint8_t value) {
    void *const update[3] = { (void *)never_called, (void *)never_called, (void *)never_called };
    CbImage im = cb_make_image(v, (void *)never_called, update);
    FaTestCb cb;
    REQUIRE(im.base, "no memory for the image");
    memset(&cb, 0, sizeof(cb));
    cb.mode  = 1;
    cb.batch = 64;
    if (at < v->len) im.base[CB_RVA_UPDATE + at] = value;
    fa_test_cb_start(im.base, &cb);
    VirtualFree(im.base, 0, MEM_RELEASE);
    return cb;
}

static NOINLINE void run(void) {
    REQUIRE(fa_test_cb_start, "needs the FA_TESTING build");
    for (int i = 0; i < 2; i++) {
        const CbVersion *v = &cb_versions[i];
        FaTestCb cb = decode(v, UNCHANGED, 0);
        CHECK(cb.installed, "%s, the unchanged function was refused", v->name);
        CHECK(cb.begin == v->begin && cb.end == v->begin + 8U && cb.tick == v->tick && cb.out == v->out &&
              cb.stride == CB_STRIDE && cb.atomic == v->atomic && cb.vt_idx == v->vt_idx, "%s, wrong layout", v->name);
        CHECK(cb.delta == -(int32_t)v->offset && cb.red == v->red && cb.green == v->green && cb.state == v->state,
              "%s, wrong wires", v->name);
    }
    for (int i = 0; i < CHANGES; i++) {
        FaTestCb cb = decode(&cb_versions[1], changes[i].at, changes[i].value);
        CHECK(!cb.installed, "accepted, %s", changes[i].what);
    }
}

int main(void) {
    test_start();
    run();
    return test_finish("decoder_patch");
}
