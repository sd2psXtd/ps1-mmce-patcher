/* The libcd names the payload serves (its stream variant, a superset of the
 * full one); test.sh checks the list against the built payload. */
static const uint16_t supported[] = {   /* = 'stream' payload variant (superset) */
    PV2_LIBCD_CdInit, PV2_LIBCD_CdSetDebug, PV2_LIBCD_CdControl, PV2_LIBCD_CdControlF,
    PV2_LIBCD_CdControlB, PV2_LIBCD_CdSync, PV2_LIBCD_CdDataSync, PV2_LIBCD_CdIntToPos,
    PV2_LIBCD_CdPosToInt, PV2_LIBCD_CdRead, PV2_LIBCD_CdReadSync, PV2_LIBCD_CdStatus,
    PV2_LIBCD_CdSearchFile, PV2_LIBCD_CdGetToc, PV2_LIBCD_CdDiskReady, PV2_LIBCD_CdMix,
    PV2_LIBCD_CdMode, PV2_LIBCD_CdLastCom, PV2_LIBCD_CdLastPos, PV2_LIBCD_CdFlush, PV2_LIBCD_CdReset,
    PV2_LIBCD_CdSyncCallback, PV2_LIBCD_CdReadyCallback, PV2_LIBCD_CdDataCallback, PV2_LIBCD_CdComstr, PV2_LIBCD_CdIntstr,
    PV2_LIBCD_CdReady, PV2_LIBCD_CdGetSector, PV2_LIBCD_CdGetSector2, PV2_LIBCD_CdReadCallback,
    PV2_LIBCD_dma_execute, PV2_LIBCD_CdReadFile, PV2_LIBCD_CdGetDiskType, PV2_LIBCD_CdPlay, PV2_LIBCD_CdRead2_95,
    PV2_LIBCD_CdGetToc2, PV2_LIBCD_CdReadBreak, PV2_LIBCD_CdReadExec, PV2_LIBCD_CdReadMode,
    /* libcd's driver level, replaced where kept code calls it (libcd_layout.c, driver_name) */
    PV2_LIBCD_CD_cw, PV2_LIBCD_CD_sync, PV2_LIBCD_CD_ready, PV2_LIBCD_CD_flush, PV2_LIBCD_CD_init, PV2_LIBCD_CD_initvol,
    PV2_LIBCD_CD_vol, PV2_LIBCD_CD_getsector, PV2_LIBCD_CD_getsector2, PV2_LIBCD_CD_datasync, PV2_LIBCD_CD_set_test_parmnum
};
