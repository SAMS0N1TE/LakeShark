/* Included by ls_report.c and the boot/NVS bench. */
#pragma once
bool ls_report_offer_pending(void)
{
    const ls_errlog_rec_t *e = ls_errlog_newest();
    if (!e || e->seq == hub_rep_seq()) return false;
    if (ls_errlog_current(e)) return true;
    hub_rep_seq_set(e->seq);
    return false;
}

void ls_report_offer_done(void)
{
    const ls_errlog_rec_t *e = ls_errlog_newest();
    if (e) hub_rep_seq_set(e->seq);
}
