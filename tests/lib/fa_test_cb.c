// Test hook of FA_CB_OPT, included by fa_testing.c

// Lets the allocator take the image for the program and installs the worker in it
FA_EXPORT void __cdecl fa_test_cb_start(void *image, FaTestCb *cb) {
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)image;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)((const uint8_t *)image + dos->e_lfanew);
    const IMAGE_SECTION_HEADER *text = IMAGE_FIRST_SECTION(nt);
    const IMAGE_DATA_DIRECTORY *ex = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    exe_base       = (uintptr_t)image;
    exe_image_size = nt->OptionalHeader.SizeOfImage;
    exe_x_start[0] = exe_base + text->VirtualAddress;
    exe_x_end[0]   = exe_x_start[0] + text->Misc.VirtualSize;
    exe_x_count    = 1;
    exe_funcs      = (const RUNTIME_FUNCTION *)(exe_base + ex->VirtualAddress);
    exe_func_count = ex->Size / (DWORD)sizeof(RUNTIME_FUNCTION);
    cfg_cb_opt       = cb->mode;
    cfg_cb_prefetchw = cb->prefetchw;
    cfg_cb_batch     = cb->batch;
    cfg_cb_d1        = cb->d1;
    cfg_cb_d2        = cb->d2;
    cfg_cb_d3        = cb->d3;
    cb_detour_active = cb_write_active = 0;
    memset(&fa_cbm, 0, sizeof(fa_cbm));
    install_cbm_worker();
    cb->installed   = cb_detour_active;
    cb->write_state = cb_write_active;
    cb->begin  = fa_cbm.begin_off;
    cb->end    = fa_cbm.end_off;
    cb->tick   = fa_cbm.tick_off;
    cb->out    = fa_cbm.mt_out_off;
    cb->stride = fa_cbm.mt_stride;
    cb->atomic = fa_cbm.atomic_off;
    cb->vt_idx = fa_cbm.vt_idx;
    cb->delta  = fa_cbm.goocb_delta;
    cb->red    = fa_cbm.goocb_red_off;
    cb->green  = fa_cbm.goocb_grn_off;
    cb->state  = fa_cbm.goocb_state_off;
}
