/* backend_probe.c: keeps AMGI's / AnkiDroid's entry point (the bridge's backend-abi feature:
 * Backend::run_service_method, protobuf in and out) in a link, for engine/rslib's size
 * comparison with the direct calls. Linked with -Wl,--undefined=afv_backend_probe_table. */
#include <stddef.h>
#include <stdint.h>

void *rsl_backend_new(const uint8_t *init, size_t len);
int rsl_backend_run(void *b, uint32_t service, uint32_t method, const uint8_t *in, size_t len, uint8_t **out,
                    size_t *out_len);
void rsl_backend_free_buf(uint8_t *p, size_t len);
void rsl_backend_free(void *b);

typedef void (*afv_backend_probe_fn)(void);
const afv_backend_probe_fn afv_backend_probe_table[] = {
    (afv_backend_probe_fn)rsl_backend_new, (afv_backend_probe_fn)rsl_backend_run,
    (afv_backend_probe_fn)rsl_backend_free_buf, (afv_backend_probe_fn)rsl_backend_free,
};

/* The backend's services reach the dirs crate's home-directory lookup, which VitaSDK's newlib does
 * not have (the direct calls never do). For the size comparison only: no user database. */
#include <errno.h>
struct passwd;
int getpwuid_r(unsigned uid, struct passwd *pwd, char *buf, size_t len, struct passwd **result)
{
    (void)uid; (void)pwd; (void)buf; (void)len;
    *result = 0;
    return ENOENT;
}
