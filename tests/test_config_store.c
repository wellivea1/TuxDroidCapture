#define _POSIX_C_SOURCE 200809L

#include "tdc/config_store.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void) {
    char tmpl[] = "/tmp/tdc-store-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir != NULL);

    char path[TDC_STORE_PATH_MAX];
    char err[TDC_STORE_ERROR_MAX];
    int n = snprintf(path, sizeof(path), "%s/nested/config.toml", dir);
    assert(n > 0 && (size_t)n < sizeof(path));

    char *data = NULL;
    size_t len = 0;
    assert(tdc_config_store_read(path, &data, &len, err) == TDC_STORE_NOT_FOUND);
    assert(data == NULL && len == 0);

    const char *v1 = "schema_version = 1\n[appearance]\ncolor_scheme = \"dark\"\n";
    assert(tdc_config_store_write_atomic(path, v1, strlen(v1), err) == TDC_STORE_OK);

    struct stat st;
    assert(stat(path, &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    assert(tdc_config_store_read(path, &data, &len, err) == TDC_STORE_OK);
    assert(len == strlen(v1) && strcmp(data, v1) == 0);
    free(data);

    /* Backup once and verify idempotent preservation */
    assert(tdc_config_store_backup(path, 1u, err) == TDC_STORE_OK);
    const char *v2 = "schema_version = 2\n";
    assert(tdc_config_store_write_atomic(path, v2, strlen(v2), err) == TDC_STORE_OK);
    assert(tdc_config_store_backup(path, 1u, err) == TDC_STORE_OK);

    char bak[TDC_STORE_PATH_MAX + 16u];
    int bn = snprintf(bak, sizeof(bak), "%s.v1.bak", path);
    assert(bn > 0 && (size_t)bn < sizeof(bak));
    assert(tdc_config_store_read(bak, &data, &len, err) == TDC_STORE_OK);
    assert(strcmp(data, v1) == 0);
    free(data);

    /* Cleanup */
    unlink(bak);
    unlink(path);
    char nested[TDC_STORE_PATH_MAX];
    int nn = snprintf(nested, sizeof(nested), "%s/nested", dir);
    assert(nn > 0 && (size_t)nn < sizeof(nested));
    rmdir(nested);
    rmdir(dir);

    printf("test_config_store: PASS\n");
    return 0;
}
