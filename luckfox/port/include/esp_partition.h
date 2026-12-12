/* A data partition as a file in LUME_DATA_DIR (<label>.bin, erased = 0xFF), for machine_store.c. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { ESP_PARTITION_TYPE_APP = 0, ESP_PARTITION_TYPE_DATA = 1 } esp_partition_type_t;
typedef enum { ESP_PARTITION_SUBTYPE_ANY = 0xff } esp_partition_subtype_t;

typedef struct {
    esp_partition_type_t type;
    esp_partition_subtype_t subtype;
    uint32_t address;
    uint32_t size;
    uint32_t erase_size;
    char label[17];
    int fd; /* the backing file */
} esp_partition_t;

/** Only the machine store's label is known ("mstore", LUME_MSTORE_SIZE bytes). */
const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype,
                                                const char *label);
esp_err_t esp_partition_read(const esp_partition_t *p, size_t offset, void *dst, size_t size);
/** Like NOR flash: bits only go from 1 to 0 (the file keeps the AND of old and new). fdatasync after. */
esp_err_t esp_partition_write(const esp_partition_t *p, size_t offset, const void *src, size_t size);
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t offset, size_t size);

#ifdef __cplusplus
}
#endif
