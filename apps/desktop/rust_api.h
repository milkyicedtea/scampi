#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ScampiTerminal ScampiTerminal;
typedef struct ScampiSsh ScampiSsh;
typedef struct ScampiTransfer ScampiTransfer;

typedef struct ScampiCell {
    uint32_t ch;
    uint32_t fg;
    uint32_t bg;
    uint16_t flags;
    uint8_t wide;
    uint8_t reserved;
} ScampiCell;

typedef struct ScampiFrame {
    size_t cols;
    size_t rows;
    size_t history_size;
    size_t display_offset;
    int32_t cursor_row;
    size_t cursor_col;
    uint8_t cursor_visible;
    uint8_t cursor_shape;
    uint32_t modes;
    ScampiCell *cells;
    size_t cell_count;
} ScampiFrame;

// Async requests. Each call below that returns a ScampiRequest* fires its
// callback exactly once (done, error, panic or cancel), never inside the call
// that started it, always from a runtime worker thread. The handle is never
// NULL; release it with scampi_request_free exactly once, before or after the
// callback (freeing does not cancel). String arguments are copied before the
// call returns.
typedef struct ScampiRequest ScampiRequest;
// `response` is the JSON envelope {"ok", "data", "error"}; the callback
// receiver owns it and frees it with scampi_string_free.
#define SCAMPI_REQUEST_DONE 0
// `response` is NULL.
#define SCAMPI_REQUEST_CANCELLED 1
typedef void (*ScampiCallback)(void *ctx, int32_t status, char *response);
// Coalesced stream wake-up: fires at most once per pending batch, from a
// runtime thread. Drain with the matching read/poll call, which clears the
// pending flag first. Never touch GUI objects here: post a queued event.
typedef void (*ScampiNotify)(void *ctx);
// Best effort: the callback still fires once (CANCELLED, or DONE when the
// request had already finished).
void scampi_request_cancel(ScampiRequest *request);
void scampi_request_free(ScampiRequest *request);

// Opens the database (NULL/empty = default path), runs migrations and stores
// the app state used by every async DB call. May be called again: the state
// is replaced, in-flight requests keep the old one. Envelope data:
// {"database": "<absolute path>"}.
char *scampi_init(const char *database_path);
// Drops the app state so the pool closes and SQLite checkpoints the WAL. Call
// from the Qt thread after the event loop ends; later async DB calls answer
// "bridge not initialised".
void scampi_shutdown(void);

char *scampi_bridge_version(void);
char *scampi_paths(void);
// data: {database, exists, connections, groups, tags, generation}.
ScampiRequest *scampi_snapshot(ScampiCallback callback, void *ctx);
// Synchronous: read once at startup, before the first paint.
char *scampi_settings(void);
// data: true. Patches are serialised in Rust (no lost updates).
ScampiRequest *scampi_settings_patch(const char *patch_json, ScampiCallback callback, void *ctx);
// Keyring calls are serialised in Rust and time out after 60 s ("keyring non
// risponde").
// data: the stored password, or null when none is stored.
ScampiRequest *scampi_password_get(int64_t connection_id, ScampiCallback callback, void *ctx);
// data: true; NULL/empty password is an error ("password mancante").
ScampiRequest *scampi_password_set(int64_t connection_id, const char *password, ScampiCallback callback, void *ctx);
// data: true.
ScampiRequest *scampi_password_delete(int64_t connection_id, ScampiCallback callback, void *ctx);
// data: {"present": bool, "value": string}; present with an empty value means
// the key needs no passphrase.
ScampiRequest *scampi_passphrase_get(const char *key_path, ScampiCallback callback, void *ctx);
// data: true; an empty passphrase is stored as a marker, NULL is an error.
ScampiRequest *scampi_passphrase_set(const char *key_path, const char *passphrase, ScampiCallback callback, void *ctx);
// data: true.
ScampiRequest *scampi_passphrase_delete(const char *key_path, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_connection_get(int64_t connection_id, ScampiCallback callback, void *ctx);
// Mutations below answer {"result": <value>, "snapshot": <snapshot>}, the
// snapshot read after the mutation in the same task.
ScampiRequest *scampi_connection_save(const char *input_json, int64_t connection_id, ScampiCallback callback,
                                      void *ctx);
ScampiRequest *scampi_connection_delete(int64_t connection_id, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_connection_duplicate(int64_t connection_id, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_connection_set_pinned(int64_t connection_id, int pinned, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_connection_set_group(int64_t connection_id, int64_t group_id, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_connection_set_last_error(int64_t connection_id, const char *message, ScampiCallback callback,
                                                void *ctx);
ScampiRequest *scampi_group_create(const char *name, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_group_rename(int64_t group_id, const char *name, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_group_delete(int64_t group_id, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_import_json(const char *json, ScampiCallback callback, void *ctx);
// Plain data (no snapshot).
ScampiRequest *scampi_last_session_get(ScampiCallback callback, void *ctx);
ScampiRequest *scampi_last_session_save(const char *ids_json, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_export_json(ScampiCallback callback, void *ctx);
ScampiRequest *scampi_xpipe_inspect(const char *storage_dir, ScampiCallback callback, void *ctx);
// Mutation: result = {connections, groups, skipped, unsupported, review,
// credentials_failed}.
ScampiRequest *scampi_import_xpipe(const char *storage_dir, const char *rdp_client, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_keys_list(ScampiCallback callback, void *ctx);
ScampiRequest *scampi_key_inspect(const char *path, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_key_generate(const char *path, const char *algorithm, const char *passphrase,
                                   ScampiCallback callback, void *ctx);
ScampiRequest *scampi_key_import(const char *source, const char *destination, const char *passphrase,
                                 ScampiCallback callback, void *ctx);
ScampiRequest *scampi_key_export_public(const char *path, ScampiCallback callback, void *ctx);
// data: true.
ScampiRequest *scampi_key_delete(const char *path, ScampiCallback callback, void *ctx);
void scampi_string_free(char *pointer);

ScampiTerminal *scampi_terminal_new(uint32_t cols, uint32_t rows);
ScampiTerminal *scampi_terminal_new_with_palette(uint32_t cols, uint32_t rows, const uint32_t *ansi,
                                                 uint32_t foreground, uint32_t background, uint32_t cursor);
void scampi_terminal_free(ScampiTerminal *handle);
void scampi_terminal_set_palette(ScampiTerminal *terminal, const uint32_t *ansi, uint32_t foreground,
                                 uint32_t background, uint32_t cursor);
int32_t scampi_terminal_feed(ScampiTerminal *handle, const uint8_t *data, size_t len);
void scampi_terminal_resize(ScampiTerminal *handle, uint32_t cols, uint32_t rows);
void scampi_terminal_scroll(ScampiTerminal *handle, int32_t lines);
uint32_t scampi_terminal_modes(const ScampiTerminal *handle);
ScampiFrame *scampi_terminal_frame(const ScampiTerminal *handle);
void scampi_terminal_frame_free(ScampiFrame *frame);
char *scampi_terminal_text_range(const ScampiTerminal *handle, size_t start_row, size_t start_col, size_t end_row,
                                 size_t end_col);
// Latest OSC 52 copy request since the last call, or NULL. *primary (may be
// NULL) is 1 for the primary selection, 0 for the clipboard.
char *scampi_terminal_take_clipboard(const ScampiTerminal *handle, int32_t *primary);
// Answers to remote queries (device attributes, cursor position) fed since the
// last call, to be written to the session; NULL when there are none.
char *scampi_terminal_take_replies(const ScampiTerminal *handle);

// Values returned by scampi_ssh_status (crates/scampi-ssh STATUS_* constants).
typedef enum ScampiSshStatus {
    ScampiSshConnecting = 0,
    ScampiSshConnected = 1,
    ScampiSshDisconnected = 2,
    ScampiSshError = 3,
} ScampiSshStatus;

// Coalesced stream wake-up: drain with scampi_ssh_read (clears the flag),
// then re-read status/error. Never NULL when a GUI needs the session.
ScampiSsh *scampi_ssh_connect_json(const char *config_json, ScampiNotify callback, void *ctx);
// Extra shell on parent's authenticated connection; start_dir may be NULL/empty.
// Closing/freeing the returned handle never affects the parent.
ScampiSsh *scampi_ssh_open_shell(ScampiSsh *parent, uint32_t cols, uint32_t rows, const char *start_dir,
                                 ScampiNotify callback, void *ctx);
uint8_t scampi_ssh_status(const ScampiSsh *handle);
// 1 when the remote target had tmux and the terminal runs inside it.
int32_t scampi_ssh_uses_tmux(const ScampiSsh *handle);
char *scampi_ssh_error(const ScampiSsh *handle);
int32_t scampi_ssh_error_kind(const ScampiSsh *handle);
// Values returned by scampi_ssh_error_kind.
#define SCAMPI_SSH_ERROR_NONE 0
#define SCAMPI_SSH_ERROR_PASSPHRASE 1
// Transport never came up (DNS/refused/timeout/jump host): the connection is
// unreachable right now. Auth and host-key failures are NOT this kind.
#define SCAMPI_SSH_ERROR_UNREACHABLE 2
char *scampi_ssh_host_key_info(const ScampiSsh *handle);
// data: whether the pending key was written.
ScampiRequest *scampi_ssh_trust_host(ScampiSsh *handle, ScampiCallback callback, void *ctx);
// Mutation: result = whether the stored fingerprint changed. The verified key
// is read from the handle before the call returns.
ScampiRequest *scampi_ssh_record_host_fingerprint(const ScampiSsh *handle, int64_t connection_id,
                                                  ScampiCallback callback, void *ctx);
ScampiRequest *scampi_ssh_exec(ScampiSsh *handle, const char *command, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_paste_upload(ScampiSsh *handle, const char *items_json, ScampiCallback callback, void *ctx);
ScampiTransfer *scampi_sftp_transfer_new(void);
void scampi_sftp_transfer_free(ScampiTransfer *transfer);
void scampi_sftp_transfer_cancel(ScampiTransfer *transfer);
char *scampi_sftp_transfer_status(ScampiTransfer *transfer);
// Completes once with the final snapshot; progress/ctx fire coalesced wake-ups.
ScampiRequest *scampi_sftp_transfer_start(ScampiSsh *handle, uint32_t slot, const char *operation,
                                          const char *local_path, const char *remote_path, ScampiTransfer *transfer,
                                          ScampiNotify progress, void *progress_ctx, ScampiCallback callback,
                                          void *ctx);
ScampiRequest *scampi_sftp_list(ScampiSsh *handle, const char *path, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_sftp_mkdir(ScampiSsh *handle, const char *path, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_sftp_create_file(ScampiSsh *handle, const char *path, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_sftp_symlink(ScampiSsh *handle, const char *link_path, const char *target,
                                   ScampiCallback callback, void *ctx);
ScampiRequest *scampi_sftp_chmod(ScampiSsh *handle, const char *path, uint32_t mode, ScampiCallback callback,
                                 void *ctx);
ScampiRequest *scampi_sftp_rename(ScampiSsh *handle, const char *old_path, const char *new_path,
                                  ScampiCallback callback, void *ctx);
ScampiRequest *scampi_sftp_delete(ScampiSsh *handle, const char *path, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_sftp_upload(ScampiSsh *handle, const char *local_path, const char *remote_path,
                                  ScampiCallback callback, void *ctx);
ScampiRequest *scampi_sftp_download(ScampiSsh *handle, const char *remote_path, const char *local_path,
                                    ScampiCallback callback, void *ctx);
// data: {"local_port": <actual>}.
ScampiRequest *scampi_ssh_create_tunnel(ScampiSsh *handle, uint16_t local_port, const char *remote_host,
                                        uint16_t remote_port, ScampiCallback callback, void *ctx);
ScampiRequest *scampi_ssh_stop_tunnel(ScampiSsh *handle, uint16_t local_port, ScampiCallback callback, void *ctx);
int32_t scampi_ssh_tunnel_stats(ScampiSsh *handle, uint16_t local_port, uint64_t *bytes_in, uint64_t *bytes_out);
ScampiRequest *scampi_network_info(ScampiCallback callback, void *ctx);
ScampiRequest *scampi_tailscale_status(ScampiCallback callback, void *ctx);
// data: {"ok": bool, "message": string}.
ScampiRequest *scampi_tailscale_set(int up, ScampiCallback callback, void *ctx);
int32_t scampi_tailscale_down_sync(void);
typedef struct ScampiReachability ScampiReachability;
// `callback` (may be NULL) fires once per batch of queued events.
ScampiReachability *scampi_reachability_new(ScampiNotify callback, void *ctx);
int32_t scampi_reachability_update(ScampiReachability *handle, const char *targets_json);
char *scampi_reachability_poll(ScampiReachability *handle);
void scampi_reachability_free(ScampiReachability *handle);
typedef struct ScampiRdp ScampiRdp;
ScampiRdp *scampi_rdp_start(const char *host, uint16_t port, const char *username, const char *password,
                            const char *domain, uint32_t width, uint32_t height, int fullscreen, const char *network,
                            int cert_ignore, const char *security);
int32_t scampi_rdp_running(ScampiRdp *handle);
int32_t scampi_rdp_exit_code(ScampiRdp *handle);
char *scampi_rdp_failure(ScampiRdp *handle);
int32_t scampi_rdp_toggle_fullscreen(ScampiRdp *handle);
void scampi_rdp_stop(ScampiRdp *handle);
void scampi_rdp_free(ScampiRdp *handle);
int32_t scampi_bitwarden_available(void);
// Mutation: result = {pushed, pulled, conflicts, errors}.
ScampiRequest *scampi_bitwarden_sync(const char *server, const char *email, const char *password, int cloud,
                                     const char *method, const char *code, ScampiCallback callback, void *ctx);
// Mutation: result = {synced, pushed, pulled, conflicts, errors}.
ScampiRequest *scampi_bitwarden_auto_sync(ScampiCallback callback, void *ctx);
// data: {"deleted": bool}.
ScampiRequest *scampi_bitwarden_delete_connection(int64_t id, ScampiCallback callback, void *ctx);
intptr_t scampi_ssh_read(ScampiSsh *handle, uint8_t *buffer, size_t capacity);
int32_t scampi_ssh_write(ScampiSsh *handle, const uint8_t *data, size_t len);
int32_t scampi_ssh_resize(ScampiSsh *handle, uint32_t cols, uint32_t rows);
void scampi_ssh_close(ScampiSsh *handle);
void scampi_ssh_free(ScampiSsh *handle);

#ifdef __cplusplus
}
#endif
