/* Production port bookkeeping, with radio and task scheduling mocked. */
extern "C" {
#include "ls_test.h"
}
extern "C" {
#include "esp_timer.h"
#include "esp_random.h"
}
#include "freertos/task.h"
#include <sys/stat.h>
#include <thread>
#include <atomic>
#include <chrono>
#include <mutex>
extern "C" UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t);
static int mesh_test_mkdir(const char *, int) { return 0; }
#define mkdir(path, mode) mesh_test_mkdir(path, mode)
static std::recursive_mutex mesh_test_mutex;
#undef portENTER_CRITICAL
#undef portEXIT_CRITICAL
#define portENTER_CRITICAL(mux) mesh_test_mutex.lock()
#define portEXIT_CRITICAL(mux) mesh_test_mutex.unlock()
#include "../../components/meshcore/ls_mesh.cpp"
#undef mkdir
extern "C" void ls_radios_test_lock(void) { mesh_test_mutex.lock(); }
extern "C" void ls_radios_test_unlock(void) { mesh_test_mutex.unlock(); }
static ls_radio_t *R0() { return ls_radio_main(); }
static unsigned bg_count()
{
    ls_radio_holders_t fg, bg;
    ls_radio_holders_copy(R0(), &fg, &bg);
    return bg.count;
}


extern "C" UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 8192; }

#ifdef _WIN32
#include <process.h>
/* mingw's tmpfile() writes to C:\ and fails without admin rights */
static FILE *host_tmpfile(void)
{
    static unsigned n;
    char path[300];
    const char *dir = getenv("TEMP");
    snprintf(path, sizeof(path), "%s/lsmesh%d_%u.tmp", dir ? dir : ".", _getpid(), n++);
    return fopen(path, "w+bD");
}
#define tmpfile host_tmpfile
#endif

LS_CASE(two_queued_packets_have_independent_delivery)
{
    int a = note_msg("first", true, 0, NULL);
    int b = note_msg("second", true, 0, NULL);
    mesh::Packet pa, pb;
    delivery_bind(&pa, a); delivery_bind(&pb, b);
    delivery_state(&pa, LS_MSG_SENDING);
    LS_EQ_INT(s_msgs[b].state, LS_MSG_QUEUED);
    delivery_state(&pa, LS_MSG_SENT); delivery_free(&pa);
    LS_EQ_INT(s_msgs[a].state, LS_MSG_SENT);
    LS_EQ_INT(s_msgs[b].state, LS_MSG_QUEUED);
    delivery_free(&pb);
    LS_EQ_INT(s_msgs[b].state, LS_MSG_FAILED);
}

LS_CASE(ring_overwrite_invalidates_ack_echo_and_delivery)
{
    int slot = note_msg("old", true, 0, "0123456789ABCDEF");
    mesh::Packet packet; delivery_bind(&packet, slot);
    s_ack[0] = {123, slot, true}; s_sent[0].slot = slot; s_sent[0].used = true;
    for (int i = 0; i < LS_MESH_MAX_MSGS; i++) note_msg("replacement", true, 0, NULL);
    LS_CHECK(!s_ack[0].used); LS_CHECK(!s_sent[0].used);
    delivery_state(&packet, LS_MSG_SENT);
    LS_EQ_INT(s_msgs[slot].state, LS_MSG_QUEUED);
}

LS_CASE(protocol_sized_history_and_sender_metadata)
{
    char text[180]; memset(text, 'x', sizeof(text) - 1); text[179] = 0;
    int slot = note_msg(text, false, 0, "0123456789ABCDEF");
    snprintf(s_msgs[slot].sender, sizeof(s_msgs[slot].sender), "sender");
    LS_EQ_INT(strlen(s_msgs[slot].text), 179);
    LS_EQ_STR(s_msgs[slot].sender, "sender");
}

LS_CASE(pool_drain_returns_all_packets_and_frees_storage)
{
    unsigned before = ls_shim_heap_outstanding();
    {
        LsPoolManager pool(4); LS_CHECK(pool.ok);
        mesh::Packet *a = pool.allocNew(), *b = pool.allocNew();
        pool.queueOutbound(a, 0, 0); pool.queueInbound(b, 0);
        pool.drain(); LS_EQ_INT(pool.getFreeCount(), 4);
    }
    LS_EQ_INT(ls_shim_heap_outstanding(), before);
}

LS_CASE(stopped_outbound_requests_are_refused)
{
    s_task = nullptr;
    LS_EQ_INT(ls_mesh_send_text_on(0, "draft"), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(ls_mesh_send_dm_id("0123456789ABCDEF", "draft"), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(ls_mesh_advertise(), ESP_ERR_INVALID_STATE);
}

extern int mesh_fake_rx_error, mesh_fake_send_error;
extern bool mesh_fake_send_done;
extern void mesh_fake_reset(void);

static void reset_port()
{
    s_task = nullptr; s_stop = false; ls_radios_reset();
    mesh_objects_free();
    if (s_msglog_buf) { heap_caps_free(s_msglog_buf); s_msglog_buf = nullptr; }
    memset(s_delivery, 0, sizeof(s_delivery));
    memset(s_ack, 0, sizeof(s_ack)); memset(s_sent, 0, sizeof(s_sent));
    memset(s_msgs, 0, sizeof(s_msgs)); s_msg_count = s_msg_head = 0;
    memset(s_peers, 0, sizeof(s_peers)); s_peer_count = 0;
    memset(&s_radio_cfg, 0, sizeof(s_radio_cfg)); s_radio_stored = false;
    s_auto_tx = false; s_auto_listen = true;
    s_msglog.open = s_peerlog.open = s_sightlog.open = false;
    s_outbox.expires = 0; s_on_air = s_rx_fault = false;
    ls_shim_ptr_in_dram_result = true;
    ls_shim_task_reset(); ls_shim_task_execute_on_create(pdFALSE);
    mesh_fake_reset();
}
static void owner_here() { s_task = xTaskGetCurrentTaskHandle(); }
static void stop_port() {
    ls_shim_task_set_state(eSuspended);
    LS_EQ_INT(ls_mesh_stop(), ESP_OK);
}

LS_CASE(owner_commands_and_snapshots_are_serialized)
{
    reset_port(); owner_here();
    const auto owner = s_task;
    std::atomic<bool> finished(false);
    std::thread caller([&]() {
        for (int i = 0; i < 40; i++) {
            int result = mesh_call([&]() -> int {
                LS_CHECK(xTaskGetCurrentTaskHandle() == owner);
                return note_msg("queued on owner", true, 0, NULL);
            });
            LS_CHECK(result >= 0 && result < LS_MESH_MAX_MSGS);
            ls_mesh_msg_t msg;
            LS_EQ_INT(ls_mesh_messages(&msg, 1), 1);
            LS_EQ_STR(msg.text, "queued on owner");
        }
        finished = true;
    });
    while (!finished) { mesh_calls_service(); vTaskDelay(1); }
    caller.join(); s_task = nullptr;
}

/* The status bar reads mesh stats every frame. An owner stuck in a radio
   call used to hold that read, and every queued call, until the UI stall
   watchdog rebooted the board on RADIOS. */
LS_CASE(stuck_owner_never_blocks_other_tasks)
{
    reset_port(); LsRadio radio; s_radio = &radio; owner_here();
    radio.setTxEnabled(true);
    mesh_stats_publish();                 /* published once, then stuck */
    std::atomic<int> stage(0);
    bool running = false, armed = false;
    int result = 0;
    std::thread caller([&]() {
        ls_mesh_stats_t st; ls_mesh_get_stats(&st);
        running = st.running; armed = st.tx_enabled;
        stage = 1;
        result = mesh_call([&]() -> int { return 7; });
        stage = 2;
    });
    const auto t0 = std::chrono::steady_clock::now();
    while (stage < 2 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3)) {
        ls_shim_time_advance(100000);      /* the bench clock moves only when told */
        vTaskDelay(1);
    }
    LS_EQ_INT(stage.load(), 2);
    while (stage < 2) { mesh_calls_service(); vTaskDelay(1); }   /* let a failed run finish */
    caller.join();
    LS_CHECK(running && armed);
    LS_EQ_INT(result, ESP_ERR_INVALID_STATE);
    for (auto &c : s_calls) LS_CHECK(!c.busy);
    /* A call the owner picks up is still answered. */
    std::thread again([&]() { result = mesh_call([&]() -> int { return 7; }); stage = 3; });
    while (stage < 3) { mesh_calls_service(); vTaskDelay(1); }
    again.join();
    LS_EQ_INT(result, 7);
    s_task = nullptr; s_radio = nullptr;
}

LS_CASE(incoming_sequence_ignores_delivery_and_history_reload)
{
    reset_port();
    uint32_t seq = ls_mesh_incoming_seq();
    int a = note_msg("outgoing", true, 0, NULL);
    LS_EQ_UINT(ls_mesh_incoming_seq(), seq);
    note_msg("incoming", false, 0, NULL);
    LS_EQ_UINT(ls_mesh_incoming_seq(), seq + 1);
    mesh::Packet packet; delivery_bind(&packet, a);
    delivery_state(&packet, LS_MSG_SENT);
    msglog_open(); msglog_flush(); msglog_open();
    LS_EQ_UINT(ls_mesh_incoming_seq(), seq + 1);
    reset_port();
}

LS_CASE(listen_preference_preserves_manual_transmit)
{
    reset_port(); LsRadio radio; s_radio = &radio; owner_here();
    radio.setTxEnabled(true);
    LS_EQ_INT(ls_mesh_set_auto(false, false), ESP_OK);
    LS_CHECK(radio.txEnabled());
    LS_EQ_INT(ls_mesh_set_auto(false, true), ESP_OK);
    radio.setTxEnabled(false);
    LS_EQ_INT(ls_mesh_set_auto(true, true), ESP_OK);
    LS_CHECK(!radio.txEnabled());
    s_task = nullptr; s_radio = nullptr;
}

LS_CASE(saved_zero_power_restores_and_manual_start_is_disarmed)
{
    reset_port(); ls_mesh_radio_t cfg = {};
    cfg.freq_hz = 910525000; cfg.sf = 7; cfg.bw_hz = 62500; cfg.power_dbm = 0;
    LS_EQ_INT(ls_mesh_set_radio(&cfg), ESP_OK);
    LS_EQ_INT(ls_mesh_set_auto(true, true), ESP_OK);
    LS_EQ_INT(ls_mesh_start(), ESP_OK);
    LS_EQ_INT(ls_lora_cfg()->power_dbm, 0);
    LS_CHECK(!ls_mesh_tx_enabled());
    stop_port();
    LS_EQ_INT(ls_mesh_start(), ESP_OK);
    LS_EQ_INT(ls_lora_cfg()->power_dbm, 0);
    stop_port(); reset_port();
}

LS_CASE(restarts_and_partial_allocation_failures_release_the_graph)
{
    reset_port(); unsigned before = ls_shim_heap_outstanding();
    for (int i = 0; i < 12; i++) {
        LS_EQ_INT(ls_mesh_start(), ESP_OK); stop_port();
        LS_CHECK(!s_mesh && !s_mgr && !s_radio);
    }
    reset_port(); LS_EQ_UINT(ls_shim_heap_outstanding(), before);
    for (unsigned i = 1; i <= 9; i++) {
        ls_shim_heap_reset(); ls_shim_heap_fail_from(i);
        LS_EQ_INT(ls_mesh_start(), ESP_ERR_NO_MEM);
        LS_CHECK(!s_mesh && !s_mgr && !s_radio);
        LS_EQ_UINT(ls_shim_heap_outstanding(), 0);
    }
    ls_shim_heap_reset(); reset_port();
}

LS_CASE(peer_restore_deduplicates_and_null_query_counts)
{
    reset_port(); peerlog_open(); ls_mesh_peer_rec_t rec = {};
    strcpy(rec.id, "0123456789ABCDEF");
    ls_rlog_append(&s_peerlog, &rec); ls_rlog_append(&s_peerlog, &rec);
    peerlog_open(); LS_EQ_INT(ls_mesh_peers(NULL, 0), 1);
    peerlog_open(); LS_EQ_INT(ls_mesh_peers(NULL, 0), 1);
    reset_port();
}

LS_CASE(receive_failure_is_reported_and_held_sends_are_refused)
{
    reset_port(); mesh_fake_rx_error = ESP_FAIL;
    LS_EQ_INT(ls_mesh_start(), ESP_FAIL); LS_CHECK(s_rx_fault); LS_CHECK(!s_mesh);
    mesh_fake_rx_error = 0; LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    ls_radio_block(R0(), true); ls_mesh_set_tx(true);
    LS_EQ_INT(ls_mesh_send_text_on(0, "held draft"), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(ls_mesh_advertise(), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(ls_mesh_radio_default(), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(ls_mesh_stop(), ESP_ERR_INVALID_STATE);
    LS_CHECK(!ls_mesh_queue_dm("0123456789ABCDEF", "held"));
    ls_mesh_stats_t stats; ls_mesh_get_stats(&stats);
    LS_CHECK(stats.held && !stats.receiving);
    ls_radio_block(R0(), false); ls_radio_paused(R0(), true);
    LS_EQ_INT(ls_mesh_stop(), ESP_ERR_INVALID_STATE);
    ls_radio_paused(R0(), false); s_on_air = true;
    LS_EQ_INT(ls_mesh_radio_default(), ESP_ERR_INVALID_STATE);
    s_on_air = false; LS_EQ_INT(mesh_receive(), ESP_OK);
    ls_mesh_get_stats(&stats); LS_CHECK(stats.receiving && !stats.rx_fault);
    stop_port(); reset_port();
}

LS_CASE(real_dispatcher_completion_and_failure_affect_only_their_packet)
{
    reset_port(); LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here(); ls_mesh_set_tx(true);
    LS_EQ_INT(ls_mesh_send_text_on(0, "first"), ESP_OK);
    LS_EQ_INT(ls_mesh_send_text_on(0, "second"), ESP_OK);
    int first = (s_msg_head + LS_MESH_MAX_MSGS - 2) % LS_MESH_MAX_MSGS;
    int second = (first + 1) % LS_MESH_MAX_MSGS;
    mesh_fake_send_done = false; ls_shim_time_advance(2000); s_mesh->loop();
    LS_EQ_INT(s_msgs[first].state, LS_MSG_SENDING);
    LS_EQ_INT(s_msgs[second].state, LS_MSG_QUEUED);
    mesh_fake_send_done = true; s_mesh->loop();
    LS_EQ_INT(s_msgs[first].state, LS_MSG_SENT);
    LS_EQ_INT(s_msgs[second].state, LS_MSG_QUEUED);
    mesh_fake_send_error = ESP_FAIL; ls_shim_time_advance(2000); s_mesh->loop();
    LS_EQ_INT(s_msgs[second].state, LS_MSG_FAILED);
    stop_port(); reset_port();
}

LS_CASE(old_history_migrates_in_ring_order_without_sender_or_text_loss)
{
    reset_port(); FILE *f = tmpfile(); LS_CHECK(f != NULL); if (!f) return;
    ls_rlog_header_t h = {LS_RLOG_MAGIC, LS_RLOG_VERSION, sizeof(mesh_legacy_msg_t), LS_MESH_MAX_MSGS, 2, 1};
    static mesh_legacy_msg_t rows[LS_MESH_MAX_MSGS]; memset(rows, 0, sizeof(rows));
    strcpy(rows[23].text, "older message"); rows[23].state = LS_MSG_IN;
    strcpy(rows[0].text, "newer message"); rows[0].state = LS_MSG_ACKED; rows[0].mine = true;
    fwrite(&h, sizeof(h), 1, f); fwrite(rows, sizeof(rows), 1, f); rewind(f);
    LS_EQ_INT(msglog_restore_legacy(f), 1);
    LS_EQ_INT(s_msg_count, 2); LS_EQ_STR(s_msgs[0].text, "older message");
    LS_EQ_STR(s_msgs[1].text, "newer message"); LS_EQ_INT(s_msgs[1].state, LS_MSG_ACKED);
    fclose(f); reset_port();
}

LS_CASE(failed_task_creation_unwinds_and_retry_can_start)
{
    reset_port(); ls_shim_task_fail_create(pdTRUE);
    LS_EQ_INT(ls_mesh_start(), ESP_ERR_NO_MEM);
    LS_CHECK(!s_mesh && !s_radio && !s_task);
    ls_shim_task_fail_create(pdFALSE);
    LS_EQ_INT(ls_mesh_start(), ESP_OK); stop_port(); reset_port();
}

LS_CASE(listener_pacing_tracks_modulation_and_bounds_bad_config)
{
    LS_EQ_UINT(ls_mesh_poll_ms(7, 62500, 32), 47);
    LS_EQ_UINT(ls_mesh_poll_ms(8, 62500, 32), 96);
    LS_EQ_UINT(ls_mesh_poll_ms(9, 62500, 16), 63);
    LS_EQ_UINT(ls_mesh_poll_ms(12, 62500, 16), 100);
    LS_EQ_UINT(ls_mesh_poll_ms(7, 500000, 32), 4);
    LS_EQ_UINT(ls_mesh_poll_ms(7, 0, 32), 1);
    LS_EQ_UINT(ls_mesh_poll_ms(255, 62500, 32), 1);
    LS_EQ_UINT(ls_mesh_poll_ms(7, 62500, 8), 1);
    for (unsigned sf = 5; sf <= 12; ++sf) {
        for (unsigned bw = 62500; bw <= 500000; bw *= 2) {
            unsigned pre = sf <= 8 ? 32 : 16;
            uint32_t ms = ls_mesh_poll_ms(sf, bw, pre);
            LS_CHECK(ms >= 1 && ms <= 100);
            if (ms > 1) LS_CHECK((uint64_t)(ms + 2) * bw <=
                                (uint64_t)(pre - 8) * (1u << sf) * 1000);
        }
    }
}

extern unsigned mesh_fake_polls;
extern int mesh_fake_packet;
extern bool mesh_fake_no_crc;
LS_CASE(packet_pending_between_polls_is_collected_at_deadline)
{
    reset_port(); ls_shim_time_set(1000000);
    LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    uint8_t byte = 0;
    LS_EQ_INT(s_radio->recvRaw(&byte, 1), 0);
    mesh_fake_packet = 1;
    ls_shim_time_advance(46999);
    LS_EQ_INT(s_radio->recvRaw(&byte, 1), 0);
    LS_EQ_INT(mesh_fake_packet, 1);
    ls_shim_time_advance(1);
    LS_EQ_INT(s_radio->recvRaw(&byte, 1), 1);
    LS_EQ_INT(byte, 0x5a); LS_EQ_UINT(s_radio->rx(), 1);
    ls_shim_time_advance(47000); mesh_fake_packet = -1;
    LS_EQ_INT(s_radio->recvRaw(&byte, 1), 0);
    LS_EQ_UINT(s_radio->bad(), 1);
    /* no checksum in its header: nobody checked it, so it is a bad one */
    ls_shim_time_advance(47000); mesh_fake_packet = 1; mesh_fake_no_crc = true;
    LS_EQ_INT(s_radio->recvRaw(&byte, 1), 0);
    LS_EQ_UINT(s_radio->bad(), 2); LS_EQ_UINT(s_radio->rx(), 1);
    stop_port(); reset_port();
}

LS_CASE(idle_dispatcher_wakes_do_not_multiply_radio_bus_polls)
{
    reset_port(); ls_shim_time_set(1000000);
    LS_EQ_INT(ls_mesh_start(), ESP_OK);
    LS_EQ_INT(ls_shim_task_last_core_id(), 0);
    LS_EQ_INT(ls_shim_task_last_priority(), 4);
    owner_here(); mesh_fake_polls = 0;
    unsigned heap = ls_shim_heap_outstanding();
    /* Model frequent stats/command wakes for one second, using real Dispatcher. */
    for (int i = 0; i < 1000; ++i) {
        s_mesh->loop(); ls_shim_time_advance(1000);
    }
    LS_EQ_UINT(mesh_fake_polls, 22);
    LS_EQ_UINT(ls_shim_heap_outstanding(), heap);
    LS_CHECK(mesh_wait_ticks() > pdMS_TO_TICKS(10));
    s_on_air = true; LS_EQ_UINT(mesh_wait_ticks(), pdMS_TO_TICKS(10));
    s_on_air = false;
    mesh::Packet *p = s_mgr->allocNew();
    s_mgr->queueInbound(p, UINT32_MAX / 2);
    LS_EQ_UINT(mesh_wait_ticks(), pdMS_TO_TICKS(10));
    s_mgr->drain();
    /* Retuning from slow to fast must invalidate the previous RX deadline. */
    ls_lora_cfg_t cfg = *ls_lora_cfg(); cfg.bw_hz = 500000;
    LS_EQ_INT(ls_lora_configure(&cfg), ESP_OK);
    s_mesh->loop(); LS_EQ_UINT(mesh_fake_polls, 23);
    LS_CHECK(mesh_wait_ticks() <= pdMS_TO_TICKS(4));
    stop_port(); reset_port();
}

LS_CASE(outbox_and_leases_notify_sleeping_mesh_owner)
{
    reset_port(); LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    ls_mesh_set_tx(true);
    unsigned before = ls_shim_task_notify_count();
    LS_CHECK(ls_mesh_queue_dm("0123456789ABCDEF", "wake"));
    LS_EQ_UINT(ls_shim_task_notify_count(), before + 1);
    (void)ls_mesh_radio_hold(true);
    LS_EQ_UINT(ls_shim_task_notify_count(), before + 2);
    LS_CHECK(ls_mesh_radio_hold(false));
    LS_EQ_UINT(ls_shim_task_notify_count(), before + 3);
    stop_port(); reset_port();
}

LS_CASE(hashtag_channel_key_comes_from_the_name)
{
    reset_port();
    /* The bench's SHA-256 is a stand-in, so this checks the folding and the
       16-byte key; on the board "#carrier" gives WjMr0wM9QS94RcTR3c7mBA==. */
    char key[LS_MESH_CHAN_PSK], low[LS_MESH_CHAN_PSK];
    LS_CHECK(hashtag_key("#Carrier", key, sizeof(key)));
    LS_CHECK(hashtag_key("#carrier", low, sizeof(low)));
    LS_EQ_STR(key, low);
    LS_EQ_INT((int)strlen(key), 24);                 /* 16 bytes of base64 */
    LS_CHECK(!hashtag_key("carrier", key, sizeof(key)));
    LS_CHECK(!hashtag_key("#", key, sizeof(key)));
    LS_EQ_INT(ls_mesh_set_channel(1, NULL, "#Car rier"), ESP_OK);
    ls_mesh_chan_t c[LS_MESH_MAX_CHANNELS];
    LS_CHECK(ls_mesh_channels(c, LS_MESH_MAX_CHANNELS) >= 2);
    LS_EQ_STR(c[1].name, "#carrier");
    LS_EQ_STR(c[1].psk, low);
    LS_EQ_INT(ls_mesh_set_channel(1, NULL, "#"), ESP_ERR_INVALID_ARG);
    reset_port();
}

LS_CASE(old_mesh_calls_act_on_the_socket_radio_handle)
{
    reset_port();
    s_auto_listen = false;
    ls_radio_t *const r = R0();
    LS_CHECK(r != NULL);
    LS_EQ_INT(ls_mesh_primary(), 0);
    LS_EQ_INT(ls_radio_job(r), LS_RADIO_JOB_MESHCORE);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == r);
    LS_EQ_INT(ls_mesh_set_primary(1), ESP_OK);
    LS_EQ_INT(ls_mesh_primary(), 1);
    LS_EQ_INT(ls_radio_job(r), LS_RADIO_JOB_MESHTASTIC);
#ifdef LS_MESH_TEST_DUAL
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == ls_radio_at(1));
    LS_CHECK(!ls_mesh_running());
#else
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == NULL);
#endif
    LS_EQ_INT(ls_mesh_set_primary(0), ESP_OK);
    LS_EQ_INT(ls_mesh_primary(), 0);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == r);

    ls_mesh_socket_t s;
    ls_mesh_socket_get(&s);
    LS_EQ_STR(s.chip, ls_lora_chip_name());
    LS_EQ_STR(s.owner, "none");
    LS_CHECK(!s.held && !s.blocked && !s.armed);
    LS_CHECK(ls_mesh_radio_hold(true));
    LS_CHECK(ls_radio_claimed(r) && ls_radio_held_fg(r));
    LS_CHECK(ls_mesh_radio_held());
    ls_mesh_socket_get(&s);
    LS_CHECK(s.held);
    LS_EQ_STR(s.owner, "host");
    LS_CHECK(ls_mesh_radio_hold(false));
    LS_CHECK(!ls_radio_claimed(r));
    ls_mesh_radio_block(true);
    LS_CHECK(ls_radio_blocked(r) && ls_mesh_radio_blocked());
    ls_mesh_socket_get(&s);
    LS_CHECK(s.blocked);
    ls_mesh_radio_block(false);
    LS_CHECK(!ls_radio_blocked(r));
    owner_here();
    ls_mesh_socket_get(&s);
    LS_EQ_STR(s.owner, "MeshCore");
    reset_port();
}

/* One long-lived task standing in for the app radio worker: a host thread is
   a FreeRTOS task here (xTaskGetCurrentTaskHandle is per thread). */
struct svc_task {
    std::atomic<int> cmd{0};
    std::atomic<bool> result{false};
    std::thread th;
    svc_task() : th([this]() {
        for (;;) {
            const int c = cmd.load();
            if (c < 0) return;
            if (!c) { std::this_thread::yield(); continue; }
            result = c == 1 ? ls_mesh_radio_hold_svc(true)
                   : c == 2 ? ls_mesh_radio_hold_svc(false)
                            : ls_mesh_radio_held_svc();
            cmd = 0;
        }
    }) {}
    bool run(int c) { cmd = c; while (cmd.load() > 0) std::this_thread::yield(); return result; }
    ~svc_task() { cmd = -1; th.join(); }
};

LS_CASE(app_service_hold_steps_aside_for_every_radio_app)
{
    reset_port();
    svc_task svc;
    /* MESHTASTIC in the background takes the idle chip. */
    LS_CHECK(svc.run(1));
    LS_CHECK(svc.run(3));
    LS_CHECK(!ls_mesh_radio_svc_yield());
    /* P25 on the LR2021 still asks (the old foreground hold made it give up),
       and waits while the service is on the part. */
    LS_CHECK(!ls_mesh_radio_wanted());
    LS_CHECK(!ls_mesh_radio_hold_bg(true));
    LS_CHECK(ls_mesh_radio_svc_yield());
    LS_CHECK(!svc.run(3));
    /* The service lets go; P25 has the chip and the service is refused. */
    LS_CHECK(svc.run(2));
    LS_CHECK(ls_mesh_radio_hold_bg(true));
    LS_CHECK(!svc.run(1));
    LS_CHECK(!ls_radio_svc_holds(R0()));
    /* P25 leaves: the service takes it back by itself. */
    LS_CHECK(ls_mesh_radio_hold_bg(false));
    LS_CHECK(!ls_mesh_radio_svc_yield());
    LS_CHECK(svc.run(1));
    /* A foreground holder (LoRa Labs) waits for the service too. */
    LS_CHECK(!ls_mesh_radio_hold(true));
    LS_CHECK(ls_mesh_radio_svc_yield());
    LS_CHECK(svc.run(2));
    LS_CHECK(ls_mesh_radio_held());
    LS_CHECK(ls_mesh_radio_hold(false));
    /* RADIOS' STOP keeps the service off as well. */
    ls_mesh_radio_block(true);
    LS_CHECK(!svc.run(1));
    ls_mesh_radio_block(false);
    LS_CHECK(svc.run(1));
    LS_CHECK(svc.run(2));
    LS_CHECK(!ls_radio_claimed(R0()));
    reset_port();
}

/* A background receiver's task: FM, P25 or ADS-B on the LR2021. */
struct bg_task {
    std::atomic<int> cmd{0};
    std::atomic<bool> result{false};
    std::thread th;
    bg_task() : th([this]() {
        for (;;) {
            const int c = cmd.load();
            if (c < 0) return;
            if (!c) { std::this_thread::yield(); continue; }
            result = c == 1 ? ls_mesh_radio_hold_bg(true)
                   : c == 2 ? ls_mesh_radio_hold_bg(false)
                            : ls_mesh_radio_wanted();
            cmd = 0;
        }
    }) {}
    bool hold(bool on) { return run(on ? 1 : 2); }
    bool wanted() { return run(3); }
    bool run(int c) { cmd = c; while (cmd.load() > 0) std::this_thread::yield(); return result; }
    ~bg_task() { cmd = -1; th.join(); }
};

static void reset_leases()
{
    reset_port();
    ls_radios_reset();
    ls_shim_time_set(1000000);
}

LS_CASE(newest_background_claimant_takes_the_chip_from_the_one_left_listening)
{
    reset_leases();
    bg_task fm, p25;
    /* FM listens on the LR2021; nobody else wants it. */
    LS_CHECK(fm.hold(true));
    LS_CHECK(!fm.wanted());
    /* P25 opens: queued until FM has let go, and FM is told to. */
    ls_shim_time_advance(200000);
    LS_CHECK(!p25.hold(true));
    LS_CHECK(fm.wanted());
    LS_CHECK(!p25.wanted());
    LS_CHECK(fm.hold(false));
    LS_CHECK(p25.hold(true));
    /* FM keeps polling in the background: refused, not queued, so P25 is
       not asked to give the chip back. */
    for (int i = 0; i < 100; i++) {
        ls_shim_time_advance(100000);
        LS_CHECK(fm.wanted());
        LS_CHECK(!fm.hold(true));
        LS_CHECK(!p25.wanted());
        LS_CHECK(p25.hold(true));
    }
    LS_EQ_UINT(bg_count(), 1);
    /* P25 closes: FM listens again. */
    LS_CHECK(p25.hold(false));
    LS_CHECK(!fm.wanted());
    LS_CHECK(fm.hold(true));
    /* The MESH screen still takes it from whoever has it. */
    ls_mesh_radio_front(true);
    LS_CHECK(fm.wanted());
    LS_CHECK(!fm.hold(true));
    LS_CHECK(!ls_radio_claimed(R0()));
    ls_mesh_radio_front(false);
    LS_CHECK(fm.hold(true));
    LS_CHECK(fm.hold(false));
    LS_CHECK(!ls_radio_claimed(R0()));
    reset_leases();
}

LS_CASE(abandoned_background_lease_does_not_hold_the_chip)
{
    reset_leases();
    {
        /* A holder that stops asking without releasing: its task ended. */
        bg_task gone, fm;
        LS_CHECK(gone.hold(true));
        /* It may only be slow: FM waits its turn at first. */
        ls_shim_time_advance(1000000);
        LS_CHECK(!fm.hold(true));
        LS_EQ_UINT(bg_count(), 2);
        ls_shim_time_advance(LS_RADIO_BG_QUIET_US);
        LS_CHECK(fm.hold(true));
        LS_EQ_UINT(bg_count(), 1);
        LS_CHECK(fm.hold(false));
        LS_CHECK(!ls_radio_claimed(R0()));
    }
    reset_leases();
    {
        /* The same, met by a foreground owner (LoRa Labs, SUB-GHZ). */
        bg_task gone;
        LS_CHECK(gone.hold(true));
        ls_shim_time_advance(LS_RADIO_BG_QUIET_US + 1);
        LS_CHECK(ls_mesh_radio_hold(true));
        LS_CHECK(ls_mesh_radio_held());
        LS_CHECK(ls_mesh_radio_hold(false));
        LS_CHECK(!ls_radio_claimed(R0()));
    }
    reset_leases();
    {
        /* And by MeshCore: its loop drops the lease once it wants the radio. */
        bg_task gone;
        LS_CHECK(gone.hold(true));
        ls_shim_time_advance(LS_RADIO_BG_QUIET_US + 1);
        ls_radio_reap(R0());
        LS_CHECK(ls_radio_claimed(R0()));              /* a radio app is on screen, nobody asks */
        ls_mesh_radio_front(true);
        ls_radio_reap(R0());
        LS_CHECK(!ls_radio_claimed(R0()));
        ls_mesh_radio_front(false);
    }
    reset_leases();
    {
        /* Dropped while still running (a stalled holder, mid-capture): it is
           told to let go, cannot take the chip back, and the new owner is
           never asked to give it up. */
        bg_task p25, fm;
        LS_CHECK(p25.hold(true));
        ls_shim_time_advance(1000000);
        LS_CHECK(!fm.hold(true));
        ls_shim_time_advance(LS_RADIO_BG_QUIET_US);
        LS_CHECK(fm.hold(true));
        LS_CHECK(p25.wanted());
        LS_CHECK(!fm.wanted());
        LS_CHECK(!p25.hold(true));
        LS_CHECK(p25.wanted());
        LS_CHECK(p25.hold(false));
        for (int i = 0; i < 100; i++) {
            ls_shim_time_advance(100000);
            LS_CHECK(p25.wanted());
            LS_CHECK(!p25.hold(true));
            LS_CHECK(!fm.wanted());
            LS_CHECK(fm.hold(true));
        }
        LS_EQ_UINT(bg_count(), 1);
        /* The owner leaves: the dropped holder is an ordinary one again. */
        LS_CHECK(fm.hold(false));
        LS_CHECK(!p25.wanted());
        LS_CHECK(p25.hold(true));
        LS_CHECK(p25.hold(false));
        LS_CHECK(!ls_radio_claimed(R0()));
    }
    reset_leases();
    {
        /* Dropped for MeshCore, with no other holder: told to let go even
           after the mesh has stopped asking, then free to ask again. */
        bg_task adsb;
        LS_CHECK(adsb.hold(true));
        ls_shim_time_advance(LS_RADIO_BG_QUIET_US + 1);
        ls_mesh_radio_front(true);
        ls_radio_reap(R0());
        ls_mesh_radio_front(false);
        LS_CHECK(!ls_radio_claimed(R0()));
        LS_CHECK(adsb.wanted());
        LS_CHECK(!adsb.hold(true));
        LS_CHECK(!ls_radio_claimed(R0()));
        LS_CHECK(adsb.hold(false));
        LS_CHECK(!adsb.wanted());
        LS_CHECK(adsb.hold(true));
        LS_CHECK(adsb.hold(false));
    }
    reset_leases();
    {
        /* A release nobody forced ends the claim: opened again, that app is
           the newest and takes the chip. */
        bg_task fm, p25;
        LS_CHECK(fm.hold(true));
        LS_CHECK(fm.hold(false));
        LS_CHECK(p25.hold(true));
        LS_CHECK(!fm.hold(true));
        LS_CHECK(p25.wanted());
        LS_CHECK(p25.hold(false));
        LS_CHECK(fm.hold(true));
        LS_CHECK(fm.hold(false));
    }
    reset_leases();
    {
        /* A holder that keeps asking is never dropped, however long it holds. */
        bg_task p25;
        LS_CHECK(p25.hold(true));
        for (int i = 0; i < 100; i++) { ls_shim_time_advance(1000000); LS_CHECK(!p25.wanted()); }
        LS_CHECK(!ls_mesh_radio_hold(true));
        LS_CHECK(ls_radio_bg(R0()));
        LS_CHECK(p25.wanted());
        LS_CHECK(p25.hold(false));
        LS_CHECK(ls_mesh_radio_held());
        LS_CHECK(ls_mesh_radio_hold(false));
    }
    reset_leases();
}

extern int mesh_fake_peek, mesh_fake_hops, mesh_fake_hop_error, mesh_fake_frame_len;
extern uint8_t mesh_fake_frame[64];
extern ls_lora_cfg_t mesh_fake_sent_cfg;
static void share_reset()
{
    if (s_share) heap_caps_free(s_share);
    s_share = nullptr;
    s_share_req = -1;
}
static int share_cmd(const char *a, const char *b = nullptr)
{
    char *v[3] = { (char *)a, (char *)b, nullptr };
    return ls_mesh_share_cmd(b ? 2 : 1, v);
}
static void share_start()
{
    reset_port(); share_reset(); ls_shim_time_set(1000000);
    LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    LS_EQ_INT(share_cmd("on"), 0);
    share_service();
}
static void share_to(uint8_t slot)
{
    for (int i = 0; i < 4 && s_share->s.slot != slot; i++) {
        ls_shim_time_advance(s_share->s.plan.dwell_us[s_share->s.slot]);
        share_service();
    }
    LS_EQ_INT(s_share->s.slot, slot);
}

LS_CASE(time_share_is_off_at_boot_and_needs_a_running_mesh)
{
    reset_port(); share_reset();
    LS_CHECK(!share_on());
    LS_EQ_INT(share_cmd("on"), 1);
    LS_CHECK(s_share != nullptr);
    LS_EQ_INT(s_share_req, -1);
    LS_EQ_INT(share_cmd("preset", "NoSuch"), 1);
    LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    mesh_fake_peek = -1;
    LS_EQ_INT(share_cmd("on"), 1);
    mesh_fake_peek = 0;
    LS_EQ_INT(share_cmd("on"), 0);
    LS_EQ_INT(s_share_req, LS_TSHARE_ON);
    LS_CHECK(!share_on());
    share_service();
    LS_CHECK(share_on());
    LS_EQ_INT(mesh_fake_hops, 1);
    LS_CHECK(share_is_mc(ls_lora_cfg()));
    LS_EQ_INT(mesh_wait_ticks(), 1);
    stop_port();
    LS_CHECK(!share_on());
    reset_port(); share_reset();
}

LS_CASE(time_share_alternates_presets_and_keeps_meshtastic_frames_out_of_meshcore)
{
    share_start();
    const ls_lora_cfg_t mc = *ls_lora_cfg();
    share_to(LS_TSHARE_MT);
    LS_EQ_INT(ls_lora_cfg()->freq_hz, 913125000);
    LS_EQ_INT(ls_lora_cfg()->sf, 9);
    LS_EQ_INT(ls_lora_cfg()->sync_word, 0x2B);
    LS_EQ_INT(ls_lora_cfg()->power_dbm, mc.power_dbm);
    mesh_fake_peek = LS_LORA_PREAMBLE;
    ls_shim_time_advance(s_share->s.plan.dwell_us[LS_TSHARE_MT] + 1000);
    share_service();
    LS_EQ_INT(s_share->s.slot, LS_TSHARE_MT);
    LS_CHECK(s_radio->isReceiving());
    const uint8_t f[24] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x7E, 0x80, 0xE7, 0xC3, 77, 0, 0, 0,
                            (uint8_t)((3 << 5) | 2), 8, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
    memcpy(mesh_fake_frame, f, sizeof(f)); mesh_fake_frame_len = sizeof(f); mesh_fake_packet = sizeof(f);
    mesh_fake_peek = LS_LORA_END;
    share_service();
    LS_EQ_INT(s_share->s.st[LS_TSHARE_MT].frames, 1);
    LS_EQ_INT(s_share->log.uniq[LS_TSHARE_MT], 1);
    LS_EQ_INT(s_share->log.who[0].from, 0xC3E7807Eu);
    ls_node_t node;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0xC3E7807Eu, &node));
    LS_EQ_INT(node.hops, 1);
    LS_CHECK(!s_radio->isReceiving());
    uint8_t buf[64];
    LS_EQ_INT(s_radio->recvRaw(buf, sizeof(buf)), 0);
    LS_EQ_UINT(s_radio->rx(), 0);
    mesh_fake_peek = 0; mesh_fake_frame_len = 0;
    share_to(LS_TSHARE_MC);
    LS_CHECK(share_is_mc(ls_lora_cfg()));
    mesh_fake_packet = 1; mesh_fake_peek = LS_LORA_END;
    share_service();
    LS_EQ_INT(s_radio->recvRaw(buf, sizeof(buf)), 1);
    LS_EQ_INT(buf[0], 0x5a);
    LS_EQ_UINT(s_radio->rx(), 1);
    LS_EQ_INT(s_radio->recvRaw(buf, sizeof(buf)), 0);
    LS_EQ_INT(share_cmd("off"), 0);
    share_service();
    LS_CHECK(!share_on());
    LS_CHECK(share_is_mc(ls_lora_cfg()));
    stop_port(); reset_port(); share_reset();
}

extern int mesh_fake_hop_us;
LS_CASE(the_plan_follows_the_measured_hop_after_64_hops)
{
    mesh_fake_hop_us = 7000;
    share_start();
    const ls_tshare_plan_t first = s_share->s.plan;
    for (int i = 0; i < 70; i++) share_to(s_share->s.slot == LS_TSHARE_MC ? LS_TSHARE_MT : LS_TSHARE_MC);
    mesh_fake_hop_us = 0;
    ls_lora_cfg_t mt = s_mesh_lora_cfg;
    LS_CHECK(ls_tshare_mt_preset("MediumFast", &mt));
    ls_tshare_plan_t want;
    ls_tshare_plan(&s_mesh_lora_cfg, &mt, 7000, s_share->detect, &want);
    LS_CHECK(want.expect_pm[LS_TSHARE_MT] < first.expect_pm[LS_TSHARE_MT]);
    LS_EQ_INT(s_share->s.plan.expect_pm[LS_TSHARE_MT], want.expect_pm[LS_TSHARE_MT]);
    LS_EQ_INT(s_share->s.plan.dwell_us[LS_TSHARE_MC], want.dwell_us[LS_TSHARE_MC]);
    stop_port(); reset_port(); share_reset();
}

LS_CASE(turning_the_share_off_from_the_meshtastic_slot_lands_on_meshcore)
{
    share_start();
    share_to(LS_TSHARE_MT);
    LS_EQ_INT(s_share->s.slot, LS_TSHARE_MT);
    LS_EQ_INT(share_cmd("off"), 0);
    share_service();
    LS_CHECK(!share_on());
    LS_EQ_INT(s_share->s.slot, LS_TSHARE_MC);
    LS_CHECK(share_is_mc(ls_lora_cfg()));
    stop_port(); reset_port(); share_reset();
}

LS_CASE(a_send_during_the_meshtastic_slot_goes_out_on_the_meshcore_preset)
{
    share_start();
    share_to(LS_TSHARE_MT);
    const uint8_t pkt[4] = { 1, 2, 3, 4 };
    LS_CHECK(!s_radio->startSendRaw(pkt, sizeof(pkt)));
    LS_EQ_INT(s_share->s.slot, LS_TSHARE_MT);
    s_radio->setTxEnabled(true);
    memset(&mesh_fake_sent_cfg, 0, sizeof(mesh_fake_sent_cfg));
    LS_CHECK(s_radio->startSendRaw(pkt, sizeof(pkt)));
    LS_CHECK(share_is_mc(&mesh_fake_sent_cfg));
    LS_EQ_INT(s_share->s.slot, LS_TSHARE_MC);
    const int hops = mesh_fake_hops;
    share_service();
    LS_EQ_INT(mesh_fake_hops, hops);
    s_on_air = false;
    s_radio->setTxEnabled(false);
    stop_port(); reset_port(); share_reset();
}

LS_CASE(the_share_log_counts_meshcore_frames_with_the_share_off)
{
    reset_port(); share_reset(); ls_shim_time_set(1000000);
    LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    LS_EQ_INT(share_cmd("clear"), 0);
    uint8_t a[40] = { (uint8_t)((4 << 2) | 1), 0, 0xAA, 0xBB, 0xCC, 0xDD };
    memcpy(mesh_fake_frame, a, sizeof(a)); mesh_fake_frame_len = sizeof(a);
    uint8_t buf[64];
    for (int i = 0; i < 2; i++) {
        mesh_fake_packet = sizeof(a);
        ls_shim_time_advance(100000);
        LS_EQ_INT(s_radio->recvRaw(buf, sizeof(buf)), (int)sizeof(a));
    }
    LS_CHECK(!share_on());
    LS_EQ_INT(s_share->log.uniq[LS_TSHARE_MC], 1);
    LS_EQ_INT(s_share->log.dup[LS_TSHARE_MC], 1);
    LS_EQ_INT(s_share->log.who[0].from, 0xDDCCBBAAu);
    stop_port(); reset_port(); share_reset();
}

#ifdef LS_MESH_TEST_DUAL
extern "C" {
extern bool t_b_present;
extern int t_b_configs, t_b_receives, t_b_sends, t_b_parks;
extern ls_lora_cfg_t t_b_cfg;
extern const ls_radio_lora_t lrb_mesh_ops;
void t_b_reset(void);
}
static ls_radio_t *RB() { return ls_radio_at(1); }

LS_CASE(meshtastic_on_radio_a_moves_meshcore_to_radio_b_and_back)
{
    reset_port(); share_reset(); t_b_reset(); ls_shim_time_set(1000000);
    LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    LS_CHECK(mesh_radio() == R0());
    LS_CHECK(ls_radio_lora(RB()) == &lrb_mesh_ops);
    const ls_lora_cfg_t mc = *ls_lora_cfg();
    s_radio->setTxEnabled(true);
    ls_shim_task_set_state(eSuspended);
    LS_EQ_INT(ls_mesh_set_primary(1), ESP_OK);
    owner_here();
    LS_CHECK(ls_mesh_running());
    LS_CHECK(mesh_radio() == RB());
    LS_CHECK(ML() == &lrb_mesh_ops);
    LS_EQ_INT(ls_radio_job(R0()), LS_RADIO_JOB_MESHTASTIC);
    LS_EQ_INT(ls_radio_job(RB()), LS_RADIO_JOB_MESHCORE);
    LS_EQ_UINT(t_b_cfg.freq_hz, mc.freq_hz);
    LS_EQ_INT(t_b_cfg.sf, mc.sf);
    LS_EQ_INT(t_b_cfg.sync_word, mc.sync_word);
    LS_EQ_INT(t_b_cfg.preamble, mc.preamble);
    LS_CHECK(t_b_receives > 0);
    LS_CHECK(!ls_mesh_tx_enabled());
    ls_radio_info_t info;
    ls_radio_info(RB(), &info);
    LS_EQ_STR(info.chip, "LR2021");
    LS_EQ_INT(info.job, LS_RADIO_JOB_MESHCORE);
    const uint8_t pkt[4] = { 1, 2, 3, 4 };
    memset(&mesh_fake_sent_cfg, 0, sizeof(mesh_fake_sent_cfg));
    LS_CHECK(!s_radio->startSendRaw(pkt, sizeof(pkt)));
    s_radio->setTxEnabled(true);
    LS_CHECK(s_radio->startSendRaw(pkt, sizeof(pkt)));
    LS_EQ_INT(t_b_sends, 1);
    LS_EQ_UINT(mesh_fake_sent_cfg.freq_hz, 0);
    LS_EQ_INT(share_cmd("on"), 1);
    s_on_air = false;
    ls_shim_task_set_state(eSuspended);
    LS_EQ_INT(ls_mesh_set_primary(0), ESP_OK);
    owner_here();
    LS_CHECK(ls_mesh_running());
    LS_CHECK(mesh_radio() == R0());
    LS_EQ_INT(ls_radio_job(RB()), LS_RADIO_JOB_NONE);
    LS_CHECK(t_b_parks > 0);
    LS_CHECK(!lrb_mesh_ops.is_receiving());
    LS_CHECK(!ls_mesh_tx_enabled());
    stop_port(); reset_port(); t_b_reset();
}

LS_CASE(without_radio_b_meshtastic_still_stops_meshcore)
{
    reset_port(); share_reset(); t_b_reset(); ls_shim_time_set(1000000);
    t_b_present = false;
    LS_EQ_INT(ls_mesh_start(), ESP_OK); owner_here();
    ls_shim_task_set_state(eSuspended);
    LS_EQ_INT(ls_mesh_set_primary(1), ESP_OK);
    LS_CHECK(!ls_mesh_running());
    LS_EQ_INT(ls_radio_job(R0()), LS_RADIO_JOB_MESHTASTIC);
    LS_EQ_INT(t_b_configs, 0);
    LS_EQ_INT(ls_mesh_set_primary(0), ESP_OK);
    owner_here();
    LS_CHECK(ls_mesh_running());
    LS_CHECK(mesh_radio() == R0());
    stop_port(); reset_port(); t_b_reset();
}
#endif
